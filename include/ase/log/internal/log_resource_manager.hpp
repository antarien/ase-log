#pragma once

/**
 * ASE RESOURCE MANAGER (NOT A COMPONENT!)
 *
 * @file        log_resource_manager.hpp
 * @design      DSGN_021
 * @brief       LogResourceManager - Flyweight Pattern fuer die spdlog-Senken und -Logger
 * @description Haelt die Besitzzeiger auf Logger und Senken AUSSERHALB des Systems, BAUT sie und
 *              haengt sie ein. Wer eine Senke oder einen Formatierer braucht, ruft hier — statt
 *              den Typ der Bibliothek selbst zu nennen.
 *
 * FLYWEIGHT PATTERN
 * - Der Manager haelt die eigentlichen Objekte, nicht das System
 * - Die Zugriffsmethoden geben rohe Zeiger heraus, nie den Besitz
 * - Erreichbar ueber log_resources(), NICHT ueber registry.ctx()
 *
 * WARUM NICHT UEBER registry.ctx(), wie das Template es vorsieht
 *
 *   Das Template setzt eine Registry voraus. ase-log hat keine, und zwar aus drei gemessenen
 *   Gruenden: `log::init` laeuft VOR Kernel::build, der Logger wird statisch herausgegeben
 *   (die Inline-Logfunktionen in log.hpp lesen `internal::logger_slot()`), und core/ase-convert
 *   loggt ohne jede Registry — seine erste `log::error`-Zeile steht dort sogar VOR dem eigenen
 *   `log::init`.
 *   Ein ctx()-Zugriff waere in allen drei Faellen ein Griff ins Leere.
 *
 *   Die Bauform bleibt deshalb dieselbe — Besitz ausserhalb des Systems, Zugriff ueber eine
 *   Fassade —, nur der Weg zur Fassade ist ein funktionslokaler static statt der Registry. Das
 *   ist derselbe Mechanismus, mit dem der C++-Standard die Lebensdauer garantiert, bevor main()
 *   laeuft, und er traegt genau die drei Faelle oben.
 *
 * WARUM DIE FABRIKEN HIER STEHEN UND NICHT IN EIGENEN DATEIEN
 *
 *   Die Ausnahme von SPDLOG_DIRECT_FORBIDDEN ist NAMENTLICH, nicht nach Verzeichnis. Sie nennt
 *   fuenf Dateien — log.hpp, log_sys.cpp, diesen Header, die zugehoerige .cpp und
 *   log_capture.cpp. Ein Header steht dort nicht, nur weil er unter `internal/` liegt. Der
 *   Meldetext der Regel sagt es woertlich: "the wrapper is complete, a new file reaching for
 *   spdlog is not building it."
 *
 *   UND ES GEHT UM DIE RICHTUNG: eine Fabrik, die `std::shared_ptr` auf eine Senke und
 *   `std::unique_ptr` auf einen Formatierer in einer OEFFENTLICHEN Signatur zurueckgibt,
 *   EXPORTIERT die Bibliothek, statt sie zu kapseln. Ein Wrapper, dessen Header den gewrappten Typ
 *   herausreicht, ist an dieser Stelle keiner mehr. Hier ist derselbe Rueckgabetyp richtig: dieser
 *   Header IST die Innenseite.
 *
 *   Die Widmung stimmt ebenfalls, und sie ist der eigentliche Grund: der Manager HAELT die
 *   Senken (park_ und take_), er HAENGT sie ein (install_logger, attach_sinks), und er BAUT sie.
 *   Bauen, Halten und Einhaengen derselben Sache gehoeren an eine Stelle.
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
 * ECS RESOURCE MANAGER HEADER COMPLIANCE
 *
 * [ ] NOT a Component - lives outside ECS registry
 * [ ] Accessed via registry.ctx().get<ResourceManager&>()
 * [ ] Private maps for resource storage
 * [ ] Components store ONLY uint32_t IDs - N/A (no component references these)
 * [ ] Header contains ONLY declarations (implementations in .cpp!)
 * [ ] Thread-safe method signatures (const where possible)
 * [ ] store_*(), get_*(), remove_*(), has_*() method pattern
 * [ ] clear_all() for shutdown cleanup
 * [ ] Private mutex for thread safety
 * [ ] Private storage for the resources
 * [ ] NO inline implementations (prevents mass rebuilds!)
 */

// Der Behaelter von SinkSet. ase-containers ist Layer 0 und damit von hier aus erlaubt; die
// Standardbibliothek waere es an dieser Stelle nicht.
#include <ase/containers/vector.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

// Forward declaration - no need to include the heavy sink headers here. Die Senkentypen selbst
// stehen ausschliesslich in log_sys.cpp und in der zugehoerigen .cpp; dieser Header nennt sie nur.
namespace spdlog {
class logger;
class formatter;
namespace details {
struct log_msg;
class log_msg_buffer;
}  // namespace details
namespace sinks {
class sink;
template <typename Mutex>
class ringbuffer_sink;
}  // namespace sinks
}  // namespace spdlog

namespace ase::log::internal {

class LogResourceManager {
public:
    LogResourceManager() = default;
    LogResourceManager(const LogResourceManager&) = delete;
    LogResourceManager& operator=(const LogResourceManager&) = delete;

    /** Closes the deferred file writer (close_deferred_file) before any slot is released. */
    ~LogResourceManager();

    /** Der aktive Server-Logger. Nullzeiger, solange keiner aufgebaut ist. */
    [[nodiscard]] spdlog::logger* get_logger() const;
    void store_logger(std::shared_ptr<spdlog::logger> logger);

    /** Der Client-Logger (ohne [SERVER]-Praefix, teilt sich die Datei-Senke des Servers). */
    [[nodiscard]] spdlog::logger* get_client_logger() const;
    void store_client_logger(std::shared_ptr<spdlog::logger> logger);

    /**
     * Der Speicherplatz selbst, als Referenz — der einzige Halter des Loggers.
     *
     * WARUM ES DIE BEIDEN NEBEN get_logger()/store_logger() GIBT: internal::logger_slot() und
     * internal::client_logger_slot() in log.hpp geben diese Referenz heraus, und ueber sie wird
     * im Baum auch ZUGEWIESEN. Ein Zeiger oder ein zweiter Wert kann das nicht tragen — die
     * Zuweisung liefe ins Leere, und zwar lautlos.
     *
     * SIE SPERREN NICHT, UND DAS IST KEINE NACHLAESSIGKEIT: eine herausgereichte Referenz kann
     * nicht geschuetzt werden, egal was die Methode tut. Wer den Logger nur LIEST, nimmt
     * get_logger(): der sperrt.
     */
    [[nodiscard]] std::shared_ptr<spdlog::logger>& logger_slot();
    [[nodiscard]] std::shared_ptr<spdlog::logger>& client_logger_slot();

    /**
     * Der Ringpuffer, den /api/logs liest — TYPISIERT gehalten, nicht als blanke Senke.
     *
     * Der Leser braucht last_formatted(), und das kennt nur der Ringpuffer-Typ. Ihn als sink zu
     * halten und beim Lesen zurueckzuverwandeln waere ein Typwechsel ohne Not; der Manager haelt
     * deshalb, was er wirklich haelt.
     */
    using RingSink = spdlog::sinks::ringbuffer_sink<std::mutex>;
    [[nodiscard]] RingSink* get_http_ring() const;
    void store_http_ring(std::shared_ptr<RingSink> ring);

    /**
     * Der Aufnahme-Ring der Startphase.
     *
     * Haelt jede Zeile zwischen install_capture_logger (erste Zeile von Kernel::build) und
     * finalize_logger_after_boot. Danach wird er zurueckgespielt und freigegeben — er ist der
     * einzige Grund, warum keine Startmeldung verlorengeht, waehrend noch keine Senke lebt,
     * solange er nicht ueberlaeuft (siehe die Zaehl-Senke darunter).
     *
     * release_capture_ring gibt den Ring UND die Zaehl-Senke frei: beide gehoeren zur Startphase
     * und enden mit ihr.
     */
    [[nodiscard]] RingSink* get_capture_ring() const;
    void store_capture_ring(std::shared_ptr<RingSink> ring);
    void release_capture_ring();

    /**
     * Die Zaehl-Senke der Startphase und ihr Stand.
     *
     * DER RING VERWIRFT SEINE AELTESTEN ZEILEN, WENN ER VOLL IST, und sagt es niemandem: spdlog
     * fuehrt einen Ueberlaufzaehler in der Queue des Rings, aber ringbuffer_sink ist final und seine
     * Queue privat. Deshalb haengt neben dem Ring eine zweite Senke am Start-Logger, die jede
     * angenommene Zeile zaehlt. Angenommen minus zurueckgespielt ist die Zahl der verdraengten
     * Zeilen, und finalize_logger_after_boot meldet sie als Warnung — ein stiller Ueberlauf sah im
     * Log aus wie ein Start, der spaeter begonnen hat.
     *
     * store_capture_counter setzt den Stand auf null: ein neuer Zaehler beginnt eine neue
     * Startphase. Gezaehlt wird OHNE die Sperre, aus demselben Grund wie beim Zeilenzaehler
     * darunter — die Senke ruft count_capture_line je Zeile aus einem beliebigen Thread.
     */
    void store_capture_counter(std::shared_ptr<spdlog::sinks::sink> sink);
    [[nodiscard]] spdlog::sinks::sink* get_capture_counter() const;
    void count_capture_line();
    [[nodiscard]] uint64_t capture_lines() const;

    /**
     * Die drei geparkten Senken.
     *
     * on_start BAUT sie, haengt sie aber noch nicht ein: waehrend des Startblocks traegt der
     * Logger NUR den Aufnahme-Ring, damit keine Zeile in einen halb fertigen Kanal faellt.
     * finalize_logger_after_boot haengt alle drei auf einmal ein und spielt den Ring in jede
     * hinein, sodass Datei, HTTP-Ring und Zaehler denselben Inhalt tragen.
     *
     * Ein take_ gibt die Senke heraus UND gibt den Platz frei: sie wird genau einmal eingehaengt.
     */
    void park_file_sink(std::shared_ptr<spdlog::sinks::sink> sink);
    void park_http_sink(std::shared_ptr<spdlog::sinks::sink> sink);
    void park_counting_sink(std::shared_ptr<spdlog::sinks::sink> sink);
    [[nodiscard]] std::shared_ptr<spdlog::sinks::sink> take_file_sink();
    [[nodiscard]] std::shared_ptr<spdlog::sinks::sink> take_http_sink();
    [[nodiscard]] std::shared_ptr<spdlog::sinks::sink> take_counting_sink();

    /**
     * Fortlaufende Nummer jeder Logzeile.
     *
     * Die Zaehlung passiert IM Manager, nicht ueber einen herausgegebenen Zeiger: ase-log ist
     * der einzige Weg, aus einem fremden Thread zu loggen, also faellt das Hochzaehlen aus
     * beliebigen Threads an. Ein roher Zeiger auf den Zaehler wuerde genau die Atomaritaet
     * verlieren, die ihn richtig macht — deshalb zwei Methoden statt eines Slots. Hochgezaehlt
     * wird von der Zaehl-Senke, die LogSystem::on_start baut; gelesen von recent_logs.
     */
    void increment_counter();
    [[nodiscard]] uint32_t log_counter() const;

    /**
     * The deferred file writer behind make_deferred_file_sink (usecase:101687 - write the log file
     * aside, AC-AVT-LOG-0001).
     *
     * open_deferred_file starts one writer thread for the given file sink; an open writer is closed
     * first, so a process holds at most one. defer_file_line hands one line to the queue and
     * returns: the writer takes the whole queue, writes it through the file sink outside the lock
     * and flushes the file after every batch, so a host tick never waits on a file that stands still.
     * An error line returns only once it is written and flushed: while the writer writes no batch,
     * the calling thread writes the queue with its line itself (register P0970), and it waits only
     * for a batch the writer is writing already. A full queue
     * (kDeferredFileMaxBytes) makes the caller wait and drops no line. close_deferred_file lets the
     * writer drain the queue, joins it and releases the file sink; log::shutdown, clear_all and the
     * destructor call it. A line that arrives after the writer has ended goes to the file in its own
     * call. The writer has its own lock, so the slots above never wait behind the file.
     */
    void open_deferred_file(std::shared_ptr<spdlog::sinks::sink> inner);
    void defer_file_line(const spdlog::details::log_msg& msg);
    void close_deferred_file();

    /** Alles freigeben - aus LogSystem::on_stop, vor der statischen Zerstoerung. */
    void clear_all();

private:
    /** The loop of the writer thread; it ends on a stop with an empty queue. */
    void run_deferred_file();

    // Direkte Member wie im Template (Section 1), nicht hinter einem Zeiger versteckt: die
    // Forward-Deklarationen oben genuegen, weil shared_ptr keinen vollstaendigen Typ braucht.
    mutable std::mutex mutex_;
    std::shared_ptr<spdlog::logger> logger_;
    std::shared_ptr<spdlog::logger> client_logger_;
    std::shared_ptr<RingSink> http_ring_;
    std::shared_ptr<RingSink> capture_ring_;
    std::shared_ptr<spdlog::sinks::sink> capture_counter_;
    std::shared_ptr<spdlog::sinks::sink> pending_file_;
    std::shared_ptr<spdlog::sinks::sink> pending_http_;
    std::shared_ptr<spdlog::sinks::sink> pending_counting_;
    std::atomic<uint32_t> counter_{0};
    std::atomic<uint64_t> capture_lines_{0};

    // The deferred file writer (open_deferred_file). deferred_wake_ wakes the writer for lines or
    // the stop; deferred_done_ wakes callers waiting for room or for their error line.
    std::mutex deferred_mutex_;
    std::condition_variable deferred_wake_;
    std::condition_variable deferred_done_;
    std::shared_ptr<spdlog::sinks::sink> deferred_inner_;
    ase::containers::Vector<spdlog::details::log_msg_buffer> deferred_pending_;
    uint64_t deferred_bytes_ = 0;
    uint64_t deferred_queued_ = 0;
    uint64_t deferred_written_ = 0;
    bool deferred_running_ = false;
    bool deferred_stopping_ = false;
    // A batch is being written outside the lock, by the writer or by a caller with an error line;
    // one writes at a time, so the file keeps the order of the queue.
    bool deferred_writing_ = false;
    std::thread deferred_writer_;
};

/**
 * Die eine Fassade auf den Manager.
 *
 * Funktionslokaler static: der C++-Standard garantiert den Aufbau beim ersten Zugriff und
 * gewaehrleistet ihn threadsicher, ohne dass eine Registry existieren muss. Genau das braucht
 * ase-log, weil es vor dem Kernel laeuft.
 */
[[nodiscard]] LogResourceManager& log_resources();

/**
 * @brief Baut die rotierende Datei-Senke fuer einen Logpfad
 * @param path Pfad der Logdatei, bereits aufgeloest (siehe resolve_log_path)
 * @return Die fertige Senke, Groesse und Generationenzahl aus prepare_log_sink
 *
 * rotate_on_open: jeder Prozessstart beginnt eine frische Datei, OHNE den vorigen Lauf zu
 * zerstoeren — der wird name.1.log. Es feuert nur bei nicht-leerer Datei.
 *
 * DIE POLITIK DAHINTER (welche Datei, wie gross, wie viele Generationen) steht in
 * internal::prepare_log_sink und wird hier nur gerufen. Die Bauform hat drei Aufrufer:
 * LogSystem::on_start, init_server_standalone und init_tui_standalone. Eine Funktion im
 * ANONYMEN Namensraum kann keine Dateigrenze ueberschreiten, und sie zu KOPIEREN waere die zweite
 * Wahrheit ueber denselben Schritt: zwei Stellen, an denen steht, wann eine Logdatei rotiert, und
 * die driften.
 */
[[nodiscard]] std::shared_ptr<spdlog::sinks::sink> make_rotating_file_sink(const std::string& path);

/**
 * Payload bytes the deferred file sink holds for its writer thread. A caller that meets this much
 * waiting payload waits for the writer to take it and never drops its line, so the bound costs
 * memory only while the file stands still: 16 MiB hold tens of thousands of lines.
 */
inline constexpr uint64_t kDeferredFileMaxBytes = 16u * 1024u * 1024u;

/**
 * @brief Puts a file sink behind the writer thread of this manager
 * @param inner The file sink that writes the file (make_rotating_file_sink), its formatter set
 * @return A callback sink that hands each line to LogResourceManager::defer_file_line, or an empty
 *         pointer when inner is empty (SinkSet::add discards it)
 *
 * The thread that logs hands its line to the queue and returns; the writer writes the queue in
 * batches through inner and flushes the file after every batch, so a host tick never waits on a
 * file that stands still (usecase:101687 - write the log file aside, AC-AVT-LOG-0001). An error
 * line returns from its call only once it is written and flushed, written by the calling thread itself
 * while the writer writes no batch. No line is dropped: a full queue
 * (kDeferredFileMaxBytes) makes the caller wait, and log::shutdown drains the queue before inner and
 * its file are released. The returned sink is a callback sink of the library and no own derivation;
 * the writer and its queue belong to the manager, which holds one deferred file per process.
 */
[[nodiscard]] std::shared_ptr<spdlog::sinks::sink> make_deferred_file_sink(
    std::shared_ptr<spdlog::sinks::sink> inner);

/**
 * @brief Baut die farbige Konsolensenke fuer ein Programm ohne ECS-Welt
 * @param pattern Ausgabemuster der Bibliothek, z.B. "%v" fuer die nackte Zeile
 * @return Die fertige Senke, bereits auf das Muster gesetzt
 *
 * Zweiter Einstieg derselben Widmung wie make_rotating_file_sink darueber: WER EINE SENKE
 * BRAUCHT, RUFT HIER, statt sie selbst zu konstruieren. Das ist keine Bequemlichkeit, sondern
 * die Trennung, fuer die es diese Fabriken gibt — die Bauform einer Senke steht an EINER Stelle,
 * und die Aufrufer nennen keinen Typ der Bibliothek.
 *
 * Sie schreibt auf stdout und faerbt nach Stufe. Fuer eine TUI ist sie deshalb FALSCH: rohe
 * ANSI-Sequenzen zerlegen einen Alternativschirm. Dieser Fall hat seine eigene Senke im
 * Rueckruf von init_tui_standalone, und das bleibt so.
 */
[[nodiscard]] std::shared_ptr<spdlog::sinks::sink> make_console_sink(const std::string& pattern);

/**
 * @brief Baut die Rueckruf-Senke, die jede fertig formatierte Zeile an einen Aufrufer reicht
 * @param callback Empfaengt die Zeile; ein Nullzeiger macht die Senke still, nicht ungueltig
 * @param user     Undurchsichtiger Zeiger, der unveraendert an den Rueckruf zurueckgeht
 * @param fmt      Der Formatierer, mit dem die Zeile erzeugt wird (make_tui_callback_formatter)
 * @return Die fertige Senke
 *
 * Dritter Einstieg derselben Widmung: WER EINE SENKE BRAUCHT, RUFT HIER. Sie gehoert hierher und
 * nicht in log_standalone.cpp: jene Datei sagt, WELCHE Senken ein Programm ohne ECS-Welt bekommt,
 * nicht wie eine Senke gebaut wird — und muesste dafuer fuenf Typen der Bibliothek nennen.
 *
 * WARUM SIE DEN FORMATIERER SELBST HAELT und nicht die Basisklasse ihn setzen laesst: die
 * Rueckruf-Senke der Bibliothek uebergibt nur den ROHDATENSATZ. Damit der Bereich in tools/ase-cli
 * byte-gleich zur Logdatei aussieht, muss die Zeile VOR dem Rueckruf formatiert werden — und der
 * geschuetzte formatter_ einer Basisklasse ist von aussen nicht erreichbar.
 */
[[nodiscard]] std::shared_ptr<spdlog::sinks::sink> make_callback_sink(
    void (*callback)(const char* line, uint32_t len, int level, void* user), void* user,
    std::shared_ptr<spdlog::formatter> fmt);

/**
 * @brief Baut den Datei-Formatierer eines Tiers oder eines Standalone-Werkzeugs
 * @param label Das Etikett, das in eckigen Klammern hinter [ASE] steht
 * @return Formatierer mit vollem Farbformat: grauer Zeitstempel, gefaerbte Stufe, %~-Meldung
 *
 * VOLLES FARB-FORMAT IN DER DATEI (Betreiber-Entscheid 2026-08-11): die Konsole IST ein tail auf
 * diese Datei, und die Farben sind Systemsprache. Das Zeitstempel-Grau kommt aus der
 * Anzeige-Politik (Generat-Getter), das Muster wird zur Laufzeit daraus zusammengesetzt — eine
 * Farbaenderung recompiliert das Generat, nie diese Datei. %~ statt %v: die Meldung geht gekuerzt
 * und semantisch gefaerbt in JEDEN Kanal.
 *
 * DAS TIER-DATEIMUSTER UND DAS STANDALONE-DATEIMUSTER SIND BYTEWEISE DASSELBE, und das ist keine
 * Beobachtung, sondern eine ZUSAGE — der Kopf von init_server_standalone sagt zu, dass die
 * Werkzeuge beim Kunden byteweise so loggen wie engine/replica/world mit dem Datei-Formatierer von
 * LogSystem::on_start. Eine Zusage, die an zwei Stellen unabhaengig nachgebaut wird, ist eine
 * Zusage ohne Halt: nichts meldete, wenn eine der beiden Stellen ein Zeichen anders setzte, und
 * beide Ausgaben saehen fuer sich plausibel aus. Mit EINER Fabrik ist die Zusage eingeloest,
 * statt beschrieben.
 *
 * WARUM DAS ETIKETT EIN `const char*` IST UND KEIN `std::string`: weil der Aufrufer eines hat.
 * LogConfig::label ist ein char[], und ein std::string an dieser Schnittstelle erzeugte im System
 * eine Umwandlung und mit ihr einen STD_STRING_FORBIDDEN-Befund an genau der Stelle, an der ein
 * Stack-Puffer sie vermeiden soll. Die Umwandlung gehoert an die BIBLIOTHEKSGRENZE, wo
 * set_pattern ohnehin einen std::string verlangt, und die liegt in der zugehoerigen .cpp. Ein
 * Standalone-Aufrufer, der einen std::string haelt, reicht `.c_str()`.
 */
[[nodiscard]] std::unique_ptr<spdlog::formatter> make_file_formatter(const char* label);

/**
 * @brief Baut den Formatierer des HTTP-Ringpuffers (/api/logs)
 * @return Formatierer ohne Farbe und ohne Datum: Uhrzeit, Stufe, Meldung
 *
 * Der Ring wird ueber HTTP gelesen und nicht in einem Terminal betrachtet, also traegt er die
 * schlichte Stufe (%#) statt der gefaerbten und keinen Tagesteil.
 */
[[nodiscard]] std::unique_ptr<spdlog::formatter> make_ring_formatter();

/**
 * @brief Baut den Datei-Formatierer eines TUI-Werkzeugs
 * @param label Das Etikett, das in eckigen Klammern hinter [ASE] steht
 * @return Formatierer ohne Farbe: die Datei eines TUI-Werkzeugs wird gelesen, nicht getailt
 *
 * WARUM DIE ZWEI TUI-FORMATIERER GETRENNT BLEIBEN: ein TUI-Werkzeug schreibt in zwei Ziele mit
 * verschiedenen Anforderungen. Die Datei wird spaeter GELESEN (schlichte Stufe, kein ANSI), der
 * Rueckrufbereich wird ANGEZEIGT (gefaerbte Stufe, kein eigenes Zeilenende). Sie zu einer Fabrik
 * mit einem Schalter zusammenzuziehen waere eine Verzweigung ueber einen Zweck, den es nicht gibt.
 */
[[nodiscard]] std::unique_ptr<spdlog::formatter> make_tui_file_formatter(const char* label);

/**
 * @brief Baut den Formatierer des TUI-Rueckrufs (der Log-Bereich des Werkzeugs)
 * @param label Das Etikett, das in eckigen Klammern hinter [ASE] steht
 * @return Formatierer mit Farbe und OHNE eigenes Zeilenende
 *
 * OHNE eigenes Zeilenende (eol ""): der Rueckruf bekommt den Datensatz EXAKT — ein mehrzeiliger
 * Datensatz schliesst selbst mit seinem Leerzeilen-Umbruch, und die Senke rendert jede
 * eingebettete Zeile; ein zusaetzliches eol wuerde dort als zweite Leerzeile erscheinen. Die
 * Datei-Formatierer daneben behalten ihr eol.
 *
 * Als shared_ptr und nicht als unique_ptr, anders als die drei darueber: dieser Formatierer geht
 * NICHT an eine Senke, die ihn uebernimmt, sondern wird von make_callback_sink im Rueckruf
 * FESTGEHALTEN — er ueberlebt den Aufruf und wird bei jeder Zeile erneut gebraucht.
 */
[[nodiscard]] std::shared_ptr<spdlog::formatter> make_tui_callback_formatter(const char* label);

/**
 * @brief Baut einen Logger aus EINER Senke und legt ihn in den Slot dieses Managers
 * @param name  Name des Loggers (erscheint dort, wo das Muster ihn ausgibt)
 * @param sink  Die fertige Senke, gebaut von internal::make_console_sink oder
 *              internal::make_rotating_file_sink
 * @param level Stufenindex wie in log.hpp: 0 TRC, 1 DBG, 2 INF, 3 WRN, 4 ERR, 5 CRT.
 *              Werte darueber werden auf CRT geklemmt, damit ein Zahlendreher nicht still
 *              alles abschaltet — eine zu laute Ausgabe faellt auf, eine stumme nicht.
 *
 * WARUM DIESER EINSTIEG HIER STEHT UND NICHT BEI DEN AUFRUFERN: der Logger-Slot GEHOERT diesem
 * Manager. Ihn zu fuellen ist derselbe Vorgang wie store_logger, nur mit dem Bauschritt davor —
 * und der Kopf ueber logger_slot in der zugehoerigen .cpp sagt die Regel dazu bereits: ein
 * Durchreicher gehoert zu dem, wohin er reicht.
 *
 * WAS ES DEN AUFRUFERN ERSPART, und das ist der Zweck, nicht ein Nebeneffekt: init() in
 * log_standalone.cpp beschreibt nur, WELCHEN Logger sein Programm braucht, und nennt keinen
 * Fremdtyp. Die Bibliothek bleibt, wo sie hingehoert: bei dem, der ihre Werte haelt.
 *
 * Idempotenz ist NICHT Sache dieser Funktion: sie ueberschreibt den Slot. Der Aufrufer
 * entscheidet, ob er einen bestehenden Logger stehenlaesst — alle drei Einstiege in
 * log_standalone.cpp tun das mit ihrem eigenen Test an ihrer ersten Zeile, und dieser Test ist
 * dort richtig aufgehoben, weil er zu ihrer Zusage gehoert, nicht zum Ablegen.
 */
void install_logger(const std::string& name, std::shared_ptr<spdlog::sinks::sink> sink,
                    uint8_t level);

/**
 * @brief Sammelbehaelter fuer die Senken EINES Loggers
 *
 * Ein Logger mit mehreren Senken braucht eine Liste, und eine Liste braucht einen Elementtyp.
 * Genau daran naennten die Standalone-Einstiege den Bibliothekstyp — nicht weil sie mit ihm
 * rechnen, sondern weil sie einen Behaelter deklarieren muessten. Dieser Behaelter nimmt ihnen
 * das ab: `add` schluckt, was die Fabriken liefern, und der Aufrufer haelt sein Ergebnis in
 * `auto`.
 *
 * KEIN ERSATZ FUER ase::containers::Vector, sondern seine Verwendung an genau einer Stelle: die
 * Liste lebt hier drin, wo der Typ genannt werden darf, statt in jeder Datei, die einen Logger
 * aufsetzt.
 */
class SinkSet {
public:
    /** @brief Haengt eine fertige Senke an. Ein leerer Zeiger wird verworfen, nicht abgelegt. */
    void add(std::shared_ptr<spdlog::sinks::sink> sink);

    /** @brief true, solange keine Senke angehaengt wurde. */
    [[nodiscard]] bool empty() const;

    /** @brief Zahl der angehaengten Senken. */
    [[nodiscard]] uint32_t size() const;

private:
    // Die beiden Einstiege, die den Behaelter AUSLESEN duerfen. Sie stehen im selben Namensraum
    // und gehoeren zum Besitzer des Logger-Slots; jeder andere bekommt den Elementtyp nicht zu
    // sehen — das ist der ganze Zweck dieser Klasse.
    friend void install_logger(const std::string& name, const SinkSet& sinks, uint8_t level,
                               uint8_t flush_level);
    friend uint32_t attach_sinks(const SinkSet& sinks);
    friend uint32_t replay_capture_ring(const SinkSet& targets);
    ase::containers::Vector<std::shared_ptr<spdlog::sinks::sink>> sinks_;
};

/**
 * @brief Baut einen Logger aus MEHREREN Senken und legt ihn in den Slot dieses Managers
 * @param name        Name des Loggers
 * @param sinks       Die gesammelten Senken; ein leerer Satz legt KEINEN Logger ab
 * @param level       Stufenindex (0 TRC .. 5 CRT), oberhalb von CRT geklemmt
 * @param flush_level Ab welcher Stufe sofort auf den Datentraeger geschrieben wird
 *
 * Zweite Form desselben Vorgangs wie install_logger mit EINER Senke darueber. Sie existiert,
 * weil ein Programm ohne ECS-Welt regelmaessig zwei Ausgaenge braucht — eine Datei und ein
 * Terminal, oder eine Datei und einen Rueckruf in eine TUI.
 *
 * DIE ZWEITE STUFE IST NICHT DIESELBE WIE DIE ERSTE, und deshalb ist sie ein eigener Parameter:
 * `level` entscheidet, WAS geschrieben wird, `flush_level`, WANN es den Puffer verlaesst. Die
 * Standalone-Einstiege setzen beide auf TRC, weil ein Werkzeug, das abstuerzt, seine letzten
 * Zeilen sonst im Puffer mitnimmt — genau die, die den Absturz erklaeren.
 *
 * EIN LEERER SATZ LEGT NICHTS AB, statt einen Logger ohne Ausgang zu erzeugen. Ein solcher
 * Logger waere das Schlimmste von beidem: er besteht jeden Null-Test und schreibt trotzdem nie
 * eine Zeile.
 */
void install_logger(const std::string& name, const SinkSet& sinks, uint8_t level,
                    uint8_t flush_level);

/**
 * @brief Richtet den Aufnahme-Ring der Startphase ein und gibt ihn als Senke zurueck
 * @param lines Fassungsvermoegen in Zeilen, zur Laufzeit gelesen aus logs/quota.conf
 *              (Schluessel boot_lines, capture_ring_lines() in internal/log_files.hpp)
 * @return Der Ring als Senke, fertig zum Anhaengen an einen Logger
 *
 * EIN Vorgang, nicht zwei: der Ring wird gebaut UND im Manager abgelegt, denn er hat zwei
 * Verwendungen, die nicht auseinanderlaufen duerfen — er ist die einzige Senke des
 * Start-Loggers, und er wird spaeter zurueckgespielt. Wer ihn baut, ohne ihn abzulegen, hat eine
 * Aufnahme, die niemand mehr findet; wer ihn ablegt, ohne ihn anzuhaengen, eine Aufnahme, in die
 * nie etwas hineinlaeuft. Beides sieht beim Start aus wie ein normaler Lauf.
 */
[[nodiscard]] std::shared_ptr<spdlog::sinks::sink> install_capture_ring(uint32_t lines);

/**
 * @brief Richtet die Zaehl-Senke der Startphase ein und gibt sie als Senke zurueck
 * @return Die Senke, fertig zum Anhaengen HINTER dem Aufnahme-Ring
 *
 * Sie zaehlt jede Zeile, die der Start-Logger annimmt, in LogResourceManager::capture_lines().
 * Wie beim Ring EIN Vorgang: gebaut UND im Manager abgelegt, damit detach_capture_ring sie
 * zusammen mit dem Ring abhaengt — eine Zaehl-Senke, die nach dem Start haengen bliebe, zaehlte
 * jede Zeile des Prozesses fuer niemanden.
 *
 * DIE REIHENFOLGE IM SENKENSATZ TRAEGT DIE ZUSAGE: der Logger bedient seine Senken in der
 * Reihenfolge des Satzes, also liegt jede gezaehlte Zeile schon im Ring, wenn sie gezaehlt wird.
 * Wer den Stand VOR dem Rueckspielen liest, kann einen Verlust deshalb nie zu gross angeben —
 * schlimmstenfalls fehlen ihm Zeilen, die ein anderer Thread genau in diesem Augenblick schreibt.
 */
[[nodiscard]] std::shared_ptr<spdlog::sinks::sink> install_capture_counter();

/**
 * @brief Haengt weitere Senken an den BESTEHENDEN Logger an
 * @param sinks Die anzuhaengenden Senken; ein leerer Satz tut nichts
 * @return Zahl der angehaengten Senken, 0 wenn kein Logger da ist
 *
 * Anders als install_logger ERSETZT das nichts: der Logger behaelt, was er hat, und bekommt
 * dazu. Genau das braucht die Startklammer — der Aufnahme-Ring muss noch haengen, waehrend die
 * echten Senken dazukommen, sonst faellt zwischen beiden Schritten eine Zeile auf den Boden.
 */
uint32_t attach_sinks(const SinkSet& sinks);

/**
 * @brief Spielt den Inhalt des Aufnahme-Rings in die angegebenen Senken
 * @param targets Die Senken, die den Rueckstand erhalten
 * @return Zahl der zurueckgespielten ZEILEN, 0 wenn kein Ring da ist oder er leer war
 *
 * JEDE aufgenommene Zeile erreicht JEDE angegebene Senke — Datei, HTTP-Ring und Zaehler zeigen
 * fuer die Startphase danach denselben Inhalt. Genau darin liegt der Zweck des Rings: ohne ihn
 * fehlte jedem dieser Kanaele alles, was vor seinem Anhaengen passiert ist, und keiner koennte
 * sagen, dass etwas fehlt.
 *
 * Der Ring bleibt danach bestehen; ihn abzuhaengen ist ein eigener Griff (detach_capture_ring).
 * Die Trennung ist Absicht: zwischen Rueckspielen und Abhaengen darf der Logger nicht ohne Ziel
 * dastehen.
 */
uint32_t replay_capture_ring(const SinkSet& targets);

/**
 * @brief Nimmt Aufnahme-Ring und Zaehl-Senke aus der Senkenliste des Loggers und gibt beide frei
 * @return true, wenn ein Ring haengte und entfernt wurde
 *
 * Der Vergleich laeuft ueber die ROHE Adresse, weil der Manager den Besitz haelt und an der
 * Senkenliste nur ein Zeiger auf dieselbe Senke steht. Nach diesem Griff traegt der Logger
 * ausschliesslich die echten Senken, und der Ring ist Geschichte — beides gehoert zusammen,
 * deshalb ist es EIN Aufruf und nicht zwei. Die Zaehl-Senke geht mit ihm: ihr Stand bleibt im
 * Manager lesbar (LogResourceManager::capture_lines), sie selbst zaehlt danach nichts mehr.
 */
bool detach_capture_ring();

}  // namespace ase::log::internal
