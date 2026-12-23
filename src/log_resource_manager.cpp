/**
 * ASE RESOURCE MANAGER IMPLEMENTATION
 *
 * @file        log_resource_manager.cpp
 * @brief       LogResourceManager - baut und haelt die Besitzzeiger auf Logger und Senken
 * @description Die Objekte selbst leben hier, ausserhalb des Systems: die Fabriken bauen sie, der
 *              Manager haelt sie, die Einstiege haengen sie ein. Alle Leser bekommen rohe Zeiger,
 *              nie den Besitz.
 *
 * @module      ase-log
 * @layer       1 (Core)
 * @category    ecs/module
 * @usecase     usecase:100361 - open the log sinks
 * @created     2026-08-22
 * @modified    2026-12-16
 * @version     00.01.36.00088 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * ECS RESOURCE MANAGER IMPLEMENTATION COMPLIANCE
 *
 * [ ] NOT a Component - lives outside ECS registry
 * [ ] Accessed via registry.ctx().get<ResourceManager&>()
 * [ ] Components store ONLY uint32_t IDs
 * [ ] Thread-safe via std::mutex
 * [ ] Proper cleanup in clear_all() - closes/stops BEFORE clearing
 * [ ] No ECS anti-patterns (this is intentionally OOP bridge code)
 * [ ] Implementations in .cpp to avoid mass rebuilds
 * [ ] Header contains ONLY declarations
 * [ ] Layer dependencies checked (only depend on lower layers)
 * [ ] NO file-level static/constexpr (constants → types.hpp)
 * [ ] Filename matches convention
 * [ ] 1 File = 1 ResourceManager
 * [ ] Folder structure matches convention (src/{category}/)
 * [ ] Layer dependencies respected (no upward dependencies)
 * [ ] NO std::shared_ptr in Components - stored HERE via Flyweight Pattern
 * [ ] External resources (shared_ptr, handles) accessed via registry.ctx()
 * [ ] ResourceManager registered in on_start() via registry.ctx().emplace<>()
 * [ ] clear_all() closes resources in REVERSE dependency order
 * [ ] clear_all() called from IniSystem::on_stop() or ShutdownSystem
 *
 * ZWEI PUNKTE DIESER LISTE TREFFEN HIER ANDERS ZU — die Abweichung steht im Header begruendet:
 * der Zugriff laeuft ueber log_resources() statt ueber registry.ctx(), weil log::init vor
 * Kernel::build laeuft und ase-convert ohne jede Registry loggt.
 * clear_all() wird entsprechend aus LogSystem::on_stop gerufen, nicht aus einem IniSystem.
 *
 * WARUM DIE FABRIKEN NICHT IN EIGENEN DATEIEN UNTER internal/ STEHEN
 *
 *   Die Ausnahme von SPDLOG_DIRECT_FORBIDDEN nennt FUENF Dateien NAMENTLICH, und eine Datei unter
 *   internal/ gehoert nicht dazu, nur weil sie dort liegt. Eine eigene Datei je Fabrik haette die
 *   Bibliothek zudem in ihren oeffentlichen Signaturen stehen und damit EXPORTIERT, statt sie zu
 *   kapseln. Ein Wrapper, der den gewrappten Typ herausreicht, hat an dieser Stelle aufgehoert,
 *   einer zu sein. Der Zweck des Schnitts — EINE Stelle je Bauform, keine zweite Fassung derselben
 *   Bytefolge — liegt damit dort, wo die Architektur die Grenze zieht.
 *
 *   DIE MUSTERFLAGGEN STEHEN IM ANONYMEN NAMENSRAUM: sie haben baumweit genau EINEN Verbraucher,
 *   die vier Formatierer-Fabriken. Ein Header, den nur seine eigene Uebersetzungseinheit braucht,
 *   ist ein Vertrag ohne Gegenpartei.
 *
 * DER AUFGESCHOBENE DATEISCHREIBER (open_deferred_file, make_deferred_file_sink)
 *
 *   Ein Thread, der eine Zeile loggt, wartet nie auf die Datei: er legt die Zeile in die
 *   Warteschlange dieses Managers, und ein Schreibthread schreibt sie stapelweise durch die
 *   rotierende Datei-Senke. Der Manager haelt Thread, Sperre und Warteschlange, weil er der Ort
 *   fuer Fremdobjekte mit eigener Lebenszeit ist; die Senke, die der Logger sieht, ist eine
 *   Rueckruf-Senke der Bibliothek und keine eigene Ableitung (usecase:101687 - write the log file
 *   aside, AC-AVT-LOG-0001).
 */

#include <ase/log/internal/log_resource_manager.hpp>

#include <spdlog/logger.h>
// callback_sink: die Zaehl-Senke der Startphase und die Senke des aufgeschobenen Dateischreibers.
// Eine fertige Senke der Bibliothek mit einem Rueckruf statt einer eigenen Ableitung — eine
// Ableitung von base_sink duerfte nur in den beiden Dateien stehen, die
// INHERITANCE_FORBIDDEN_EXCEPT_ECS namentlich ausnimmt (siehe unten).
#include <spdlog/sinks/callback_sink.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/sinks/sink.h>
// log_msg_buffer: eine Zeile der Warteschlange haelt ihren Text selbst, denn der Puffer des
// Aufrufers lebt nur bis zur Rueckkehr seines Logaufrufs.
#include <spdlog/details/log_msg_buffer.h>

// std::remove_if fuer detach_capture_ring, std::size_t fuer die Ringgroesse. Beide sind hier
// zulaessig: diese Datei ist die Umhuellung selbst, nicht ihr Verbraucher.
#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace ase::log::internal {

// DIE DREI MUSTERFLAGGEN UND DIE SIEBEN FABRIKEN STEHEN NICHT HIER, sondern in src/log_capture.cpp
// — ihr VERTRAG steht im Header dieser Datei, und wer sie sucht, findet sie darueber.
//
// Der Grund ist keine Widmungsfrage, sondern eine Erlaubnisfrage: eine Musterflagge LEITET von
// spdlog::custom_flag_formatter AB und ueberschreibt dessen rein virtuelle Fabrikmethode. Damit
// braucht ihr Rumpf drei namentliche Ausnahmen gleichzeitig (SPDLOG_DIRECT_FORBIDDEN,
// INHERITANCE_FORBIDDEN_EXCEPT_ECS, PROTOTYPE_PATTERN_FORBIDDEN), und diese Datei traegt nur die
// erste. Die Schnittmenge der drei Listen enthaelt log_sys.cpp und log_capture.cpp; die
// Begruendung der Wahl steht am Rumpf selbst.
//
// EIN HEADER DARF DEN VERTRAG TRAGEN, weil dort keine Ableitung steht — nur die Definition
// braucht die Ausnahmen. Deshalb bleibt die Deklaration beim Besitzer der Senken, wo sie
// hingehoert, und nur der Rumpf zieht dorthin, wo er stehen darf.

// Der Schreibthread darf das Ende des Prozesses nicht ueberleben: ein noch verbundener Thread
// beendet den Prozess in seinem Destruktor. Deshalb schliesst der Destruktor den Schreiber zuerst,
// und die Zeilen, die noch in der Warteschlange stehen, erreichen die Datei.
LogResourceManager::~LogResourceManager() {
    close_deferred_file();
}

spdlog::logger* LogResourceManager::get_logger() const {
    const std::lock_guard<std::mutex> guard(mutex_);
    return logger_.get();
}

void LogResourceManager::store_logger(std::shared_ptr<spdlog::logger> logger) {
    const std::lock_guard<std::mutex> guard(mutex_);
    logger_ = std::move(logger);
}

spdlog::logger* LogResourceManager::get_client_logger() const {
    const std::lock_guard<std::mutex> guard(mutex_);
    return client_logger_.get();
}

void LogResourceManager::store_client_logger(std::shared_ptr<spdlog::logger> logger) {
    const std::lock_guard<std::mutex> guard(mutex_);
    client_logger_ = std::move(logger);
}

std::shared_ptr<spdlog::logger>& LogResourceManager::logger_slot() {
    return logger_;
}

std::shared_ptr<spdlog::logger>& LogResourceManager::client_logger_slot() {
    return client_logger_;
}

LogResourceManager::RingSink* LogResourceManager::get_http_ring() const {
    const std::lock_guard<std::mutex> guard(mutex_);
    return http_ring_.get();
}

void LogResourceManager::store_http_ring(std::shared_ptr<RingSink> ring) {
    const std::lock_guard<std::mutex> guard(mutex_);
    http_ring_ = std::move(ring);
}

LogResourceManager::RingSink* LogResourceManager::get_capture_ring() const {
    const std::lock_guard<std::mutex> guard(mutex_);
    return capture_ring_.get();
}

void LogResourceManager::store_capture_ring(std::shared_ptr<RingSink> ring) {
    const std::lock_guard<std::mutex> guard(mutex_);
    capture_ring_ = std::move(ring);
}

void LogResourceManager::release_capture_ring() {
    const std::lock_guard<std::mutex> guard(mutex_);
    capture_ring_.reset();
    capture_counter_.reset();
}

void LogResourceManager::store_capture_counter(std::shared_ptr<spdlog::sinks::sink> sink) {
    const std::lock_guard<std::mutex> guard(mutex_);
    capture_counter_ = std::move(sink);
    capture_lines_.store(0, std::memory_order_relaxed);
}

spdlog::sinks::sink* LogResourceManager::get_capture_counter() const {
    const std::lock_guard<std::mutex> guard(mutex_);
    return capture_counter_.get();
}

// Wie der Zeilenzaehler unten OHNE die Sperre: die Zaehl-Senke ruft das je Zeile der Startphase,
// aus jedem Thread, der dann loggt. relaxed genuegt, weil der Leser in finalize_logger_after_boot
// den Stand VOR dem Rueckspielen liest — die Ordnung zwischen Ring und Zaehlung stiftet die Sperre
// des Rings, nicht dieser Wert (Begruendung an install_capture_counter im Header).
void LogResourceManager::count_capture_line() {
    capture_lines_.fetch_add(1, std::memory_order_relaxed);
}

uint64_t LogResourceManager::capture_lines() const {
    return capture_lines_.load(std::memory_order_relaxed);
}

// Die drei Parkplaetze. Ein park_ legt ab, ein take_ nimmt heraus UND raeumt den Platz: eine
// geparkte Senke wird genau einmal eingehaengt, und ein zweiter Griff soll leer ausgehen statt
// dieselbe Senke ein zweites Mal in die Liste zu legen.
void LogResourceManager::park_file_sink(std::shared_ptr<spdlog::sinks::sink> sink) {
    const std::lock_guard<std::mutex> guard(mutex_);
    pending_file_ = std::move(sink);
}

void LogResourceManager::park_http_sink(std::shared_ptr<spdlog::sinks::sink> sink) {
    const std::lock_guard<std::mutex> guard(mutex_);
    pending_http_ = std::move(sink);
}

void LogResourceManager::park_counting_sink(std::shared_ptr<spdlog::sinks::sink> sink) {
    const std::lock_guard<std::mutex> guard(mutex_);
    pending_counting_ = std::move(sink);
}

std::shared_ptr<spdlog::sinks::sink> LogResourceManager::take_file_sink() {
    const std::lock_guard<std::mutex> guard(mutex_);
    return std::move(pending_file_);
}

std::shared_ptr<spdlog::sinks::sink> LogResourceManager::take_http_sink() {
    const std::lock_guard<std::mutex> guard(mutex_);
    return std::move(pending_http_);
}

std::shared_ptr<spdlog::sinks::sink> LogResourceManager::take_counting_sink() {
    const std::lock_guard<std::mutex> guard(mutex_);
    return std::move(pending_counting_);
}

// Der Zaehler laeuft OHNE die Sperre: er ist selbst atomar, und die Zaehl-Senke ruft ihn je
// Logzeile aus einem beliebigen Thread. Die Sperre daneben schuetzt die Zeiger-Slots, nicht
// diesen Wert — sie hier zu nehmen wuerde jede Logzeile des Prozesses serialisieren, ohne
// irgendetwas sicherer zu machen.
void LogResourceManager::increment_counter() {
    counter_.fetch_add(1, std::memory_order_relaxed);
}

uint32_t LogResourceManager::log_counter() const {
    return counter_.load(std::memory_order_relaxed);
}

// An open writer is closed first: a process holds one deferred file, and a second open would
// otherwise leave the first writer without anyone who joins it.
void LogResourceManager::open_deferred_file(std::shared_ptr<spdlog::sinks::sink> inner) {
    close_deferred_file();
    if (!inner) {
        return;
    }
    const std::lock_guard<std::mutex> guard(deferred_mutex_);
    deferred_inner_ = std::move(inner);
    deferred_bytes_ = 0;
    deferred_stopping_ = false;
    deferred_running_ = true;
    deferred_writer_ = std::thread([this]() { run_deferred_file(); });
}

// The caller waits only for room in a full queue and, for an error line, until that line is
// written and flushed: an error explains a crash, and the crash must find it on disk.
void LogResourceManager::defer_file_line(const spdlog::details::log_msg& msg) {
    std::unique_lock<std::mutex> lock(deferred_mutex_);
    deferred_done_.wait(lock, [this]() {
        return !deferred_running_ || deferred_bytes_ < kDeferredFileMaxBytes;
    });
    if (!deferred_running_) {
        // The writer has ended: the line goes to the file in this call, so it is not lost.
        if (deferred_inner_) {
            deferred_inner_->log(msg);
            deferred_inner_->flush();
        }
        return;
    }
    deferred_pending_.emplace_back(msg);
    deferred_bytes_ += static_cast<uint64_t>(msg.payload.size());
    deferred_queued_ += 1u;
    const uint64_t seq = deferred_queued_;
    /* AN ERROR LINE IS WRITTEN BY ITS OWN THREAD WHILE THE WRITER WRITES NO BATCH (register P0970, AC-AVT-ECS-0007):
     * the caller waited until the writer thread had taken, written and flushed its line, and the writer, a thread
     * outside the budget cores, waited for a core first; the kernel budget run 1797460162 held AvatarHostStikSystem
     * 202063 us off the core with one blocked switch behind its ERR line. The caller takes the queue up to its line,
     * writes and flushes it outside the lock and marks it written, exactly as the writer does with a batch; the mark
     * deferred_writing_ lets one batch be written at a time, so the file keeps the order of the queue and the line is
     * on disk when the call returns. Only a batch the writer is writing already is waited for. */
    if (msg.level >= spdlog::level::err && !deferred_writing_) {
        ase::containers::Vector<spdlog::details::log_msg_buffer> batch;
        batch.swap(deferred_pending_);
        const uint64_t upto = deferred_queued_;
        deferred_bytes_ = 0;
        deferred_writing_ = true;
        deferred_done_.notify_all();
        lock.unlock();
        for (const spdlog::details::log_msg_buffer& line : batch) {
            deferred_inner_->log(line);
        }
        deferred_inner_->flush();
        lock.lock();
        deferred_written_ = upto;
        deferred_writing_ = false;
        deferred_done_.notify_all();
        deferred_wake_.notify_one();
        return;
    }
    deferred_wake_.notify_one();
    if (msg.level >= spdlog::level::err) {
        deferred_done_.wait(lock, [this, seq]() {
            return deferred_written_ >= seq || !deferred_running_;
        });
    }
}

// The writer takes the whole queue, frees the room for the callers at once and writes the batch
// outside the lock. It ends only on a stop with an empty queue, and in the same hold of the lock it
// marks itself ended, so no line can arrive between the last batch and the end.
void LogResourceManager::run_deferred_file() {
    ase::containers::Vector<spdlog::details::log_msg_buffer> batch;
    std::unique_lock<std::mutex> lock(deferred_mutex_);
    while (true) {
        // a batch a caller writes with its error line is waited out (P0970): the writer neither writes beside it
        // nor ends before it, so the order of the file and the file sink stand until the caller is done
        deferred_wake_.wait(lock, [this]() {
            return (!deferred_pending_.empty() || deferred_stopping_) && !deferred_writing_;
        });
        if (deferred_pending_.empty()) {
            break;
        }
        batch.swap(deferred_pending_);
        const uint64_t upto = deferred_queued_;
        deferred_bytes_ = 0;
        deferred_writing_ = true;
        deferred_done_.notify_all();
        lock.unlock();
        for (const spdlog::details::log_msg_buffer& line : batch) {
            deferred_inner_->log(line);
        }
        deferred_inner_->flush();
        batch.clear();
        lock.lock();
        deferred_written_ = upto;
        deferred_writing_ = false;
        deferred_done_.notify_all();
    }
    deferred_running_ = false;
    deferred_done_.notify_all();
}

// The writer drains the queue before it ends; join waits for that, also while the file stands
// still. Only then is the file sink released, so its file closes after its last line.
void LogResourceManager::close_deferred_file() {
    {
        const std::lock_guard<std::mutex> guard(deferred_mutex_);
        deferred_stopping_ = true;
    }
    deferred_wake_.notify_all();
    if (deferred_writer_.joinable()) {
        deferred_writer_.join();
    }
    const std::lock_guard<std::mutex> guard(deferred_mutex_);
    deferred_running_ = false;
    deferred_stopping_ = false;
    deferred_inner_.reset();
}

// Aus LogSystem::on_stop gerufen, damit kein spdlog-Objekt in die statische Zerstoerung
// hineinlebt. Der aufgeschobene Dateischreiber schliesst ZUERST: er schreibt seine Warteschlange
// noch durch die Datei-Senke, bevor die Slots fallen. Der Zaehler bleibt stehen: er ist eine
// Zaehlung, kein Betriebsmittel, und eine spaete Abfrage soll die Zahl der Zeilen sehen, nicht
// eine Null.
void LogResourceManager::clear_all() {
    close_deferred_file();
    const std::lock_guard<std::mutex> guard(mutex_);
    logger_.reset();
    client_logger_.reset();
    http_ring_.reset();
    capture_ring_.reset();
    capture_counter_.reset();
    pending_file_.reset();
    pending_http_.reset();
    pending_counting_.reset();
}

LogResourceManager& log_resources() {
    static LogResourceManager instance;
    return instance;
}

/**
 * @brief The one storage slot for the server logger — see "WO DER LOGGER LIEGT" in log.hpp.
 *
 * Ein ECS-System haelt keinen Zustand: der Logger liegt in diesem Manager, und jede freie
 * Funktion in log.hpp liest ihn ueber internal::logger_slot(), ohne einen statischen
 * System-Aufruf (STATIC_SYSTEM_CALLS_FORBIDDEN, WRFL_ASE_MODULE_DEPENDENCIES.md Section 3).
 *
 * Die Funktion gibt den Slot des LogResourceManagers selbst zurueck, nicht einen zweiten Zeiger:
 * die Inline-Logfunktionen lesen ueber diese Referenz, und die Einstiege des Moduls weisen ueber
 * sie auch ZU. Ein Rueckgabewert waere hier kein Detail, sondern ein stiller Verlust — die
 * Zuweisung liefe ins Leere.
 *
 * Die beiden Funktionen tun nichts, als den Slot dieses Managers durchzureichen, und ein
 * Durchreicher gehoert zu dem, wohin er reicht.
 */
std::shared_ptr<spdlog::logger>& logger_slot() {
    return log_resources().logger_slot();
}

std::shared_ptr<spdlog::logger>& client_logger_slot() {
    return log_resources().client_logger_slot();
}

/*
 * DER BAUSCHRITT VOR DEM ABLEGEN.
 *
 * Er gehoert nicht nach init() in log_standalone.cpp: jene Datei muesste dafuer den Logger-Typ und
 * die Stufenkonstante der Bibliothek nennen, obwohl ihre Widmung eine andere ist: sie sagt,
 * WELCHEN Logger ein Programm ohne ECS-Welt bekommt, nicht WIE einer entsteht. Der Slot gehoert
 * diesem Manager, also gehoert das Fuellen des Slots hierher — dieselbe Begruendung, die
 * logger_slot() darueber hergefuehrt hat.
 *
 * DIE STUFE KOMMT ALS ZAHL HEREIN, NICHT ALS BIBLIOTHEKSTYP, und das ist der Punkt der ganzen
 * Uebung: der Aufrufer haelt log.hpp's kLogLevelInfo in der Hand, einen uint8_t, und muss
 * dafuer nichts von der Bibliothek wissen. Die Umrechnung passiert genau hier, wo sie erlaubt
 * ist und wo sie nur EINMAL steht.
 */
void install_logger(const std::string& name, std::shared_ptr<spdlog::sinks::sink> sink,
                    uint8_t level) {
    auto logger = std::make_shared<spdlog::logger>(name, std::move(sink));

    // Geklemmt statt durchgereicht: spdlog kennt ueber `critical` hinaus noch `off`, und ein
    // Zahlendreher landete sonst dort — der Logger existierte, schriebe aber nie eine Zeile.
    // Eine zu laute Ausgabe faellt beim ersten Blick ins Terminal auf, eine stumme nie.
    const auto lvl = level >= static_cast<uint8_t>(spdlog::level::critical)
                         ? spdlog::level::critical
                         : static_cast<spdlog::level::level_enum>(level);
    logger->set_level(lvl);

    log_resources().store_logger(std::move(logger));
}

void SinkSet::add(std::shared_ptr<spdlog::sinks::sink> sink) {
    // Ein leerer Zeiger wird verworfen statt abgelegt: die Fabriken geben einen zurueck, wenn
    // ihre Quelle fehlt (kein Logpfad, kein Rueckruf), und ein Nullzeiger in der Senkenliste
    // laesst die Bibliothek beim ERSTEN Schreibversuch fallen, nicht beim Anhaengen. Der
    // Aufrufer sieht den Unterschied dann an size(), bevor irgendetwas passiert ist.
    if (!sink) return;
    sinks_.push_back(std::move(sink));
}

bool SinkSet::empty() const {
    return sinks_.empty();
}

uint32_t SinkSet::size() const {
    return static_cast<uint32_t>(sinks_.size());
}

void install_logger(const std::string& name, const SinkSet& sinks, uint8_t level,
                    uint8_t flush_level) {
    // Ohne Senke KEIN Logger. Ein Logger mit leerer Senkenliste besteht jeden Null-Test und
    // schreibt trotzdem nie eine Zeile — der Aufrufer haelt sich fuer eingerichtet und ist blind.
    // Bleibt der Slot leer, faellt es am naechsten `if (internal::logger_slot())` sofort auf.
    if (sinks.empty()) return;

    auto logger = std::make_shared<spdlog::logger>(name, sinks.sinks_.begin(), sinks.sinks_.end());

    const auto to_level = [](uint8_t v) {
        return v >= static_cast<uint8_t>(spdlog::level::critical)
                   ? spdlog::level::critical
                   : static_cast<spdlog::level::level_enum>(v);
    };
    logger->set_level(to_level(level));
    logger->flush_on(to_level(flush_level));

    log_resources().store_logger(std::move(logger));
}

// The sink the logger sees is a callback sink: its flush is empty, so flush_on at every level
// costs the caller nothing, and the writer flushes the file after every batch instead.
std::shared_ptr<spdlog::sinks::sink> make_deferred_file_sink(std::shared_ptr<spdlog::sinks::sink> inner) {
    if (!inner) {
        return nullptr;  // no file sink to defer: SinkSet::add discards the empty pointer
    }
    log_resources().open_deferred_file(std::move(inner));
    return std::make_shared<spdlog::sinks::callback_sink_mt>(
        [](const spdlog::details::log_msg& msg) { log_resources().defer_file_line(msg); });
}

std::shared_ptr<spdlog::sinks::sink> install_capture_ring(uint32_t lines) {
    auto ring = std::make_shared<LogResourceManager::RingSink>(static_cast<std::size_t>(lines));
    log_resources().store_capture_ring(ring);
    return ring;
}

std::shared_ptr<spdlog::sinks::sink> install_capture_counter() {
    // Der Rueckruf greift ueber die Fassade auf den Manager zu, nicht ueber einen gefangenen
    // Zeiger: der Manager ist ein funktionslokaler static und lebt laenger als jede Senke.
    auto counter = std::make_shared<spdlog::sinks::callback_sink_mt>(
        [](const spdlog::details::log_msg&) { log_resources().count_capture_line(); });
    log_resources().store_capture_counter(counter);
    return counter;
}

uint32_t attach_sinks(const SinkSet& sinks) {
    auto& slot = logger_slot();
    if (!slot) return 0;
    for (const auto& s : sinks.sinks_) {
        slot->sinks().push_back(s);
    }
    return sinks.size();
}

uint32_t replay_capture_ring(const SinkSet& targets) {
    auto* ring = log_resources().get_capture_ring();
    if (ring == nullptr || targets.empty()) return 0;

    // last_raw() gibt die aufgenommenen Rohdatensaetze; jeder geht durch JEDE Zielsenke, damit
    // kein Kanal einen Teil der Startphase auslaesst. Die Reihenfolge bleibt die der Aufnahme.
    auto captured = ring->last_raw();
    for (auto& msg : captured) {
        for (const auto& s : targets.sinks_) {
            s->log(msg);
        }
    }
    return static_cast<uint32_t>(captured.size());
}

bool detach_capture_ring() {
    auto& res = log_resources();
    auto* ring = res.get_capture_ring();
    if (ring == nullptr) return false;
    // Die Zaehl-Senke geht mit dem Ring: haengen bliebe sie, zaehlte sie jede Zeile des Prozesses
    // fuer niemanden. Ein Nullzeiger (kein Zaehler eingerichtet) trifft in der Liste nichts.
    auto* counter = res.get_capture_counter();

    auto& slot = logger_slot();
    if (slot) {
        // Ueber die ROHE Adresse vergleichen: der Manager haelt den Besitz, in der Senkenliste des
        // Loggers steht nur ein zweiter Zeiger auf dieselbe Senke. Ein Vergleich der shared_ptr
        // waere hier nicht falsch, aber er verlangte den Besitzzeiger — und den gibt der Manager
        // absichtlich nicht heraus.
        auto& sinks_vec = slot->sinks();
        const auto is_capture = [ring, counter](const std::shared_ptr<spdlog::sinks::sink>& s) {
            return s.get() == ring || s.get() == counter;
        };
        sinks_vec.erase(std::remove_if(sinks_vec.begin(), sinks_vec.end(), is_capture),
                        sinks_vec.end());
    }
    res.release_capture_ring();
    return true;
}

}  // namespace ase::log::internal
