/**
 * ASE LOG - ACCEPTANCE PROGRAM OF THE LOG SINKS
 *
 * @file        test_log_acceptance.cpp
 * @brief       Judges every criterion of core/ase-log/acceptance/ against the real logger of init_tui_standalone
 * @description Register P0867: a host tick of the Vivarium stood 198 ms after its last log line while its thread spent
 *              28 ms on a core (run 1797224516 of ase-adp-godot-acceptance-test). AC-AVT-LOG-0001 installs the real
 *              logger of init_tui_standalone over a named pipe as its log file, shrinks the pipe to one page and lets
 *              its reader start only after stall_ms: a file that stands still. Every info call is timed; a call that
 *              waits for the file waits the whole stall. After log::shutdown the reader has to hold every byte of
 *              every line, so a sink that drops lines is red as well. The counter probe logs every line at the
 *              error level, and an error line waits until it is in the file.
 *
 * @module      ase-log
 * @layer       1 (Core)
 * @design      DSGN_016
 * @category    process/validation/check
 * @usecase     usecase:101687 - write the log file aside
 * @actor       Engine Log Keeper
 * @created     2026-12-14
 * @modified    2026-12-14
 * @version     00.00.01.00001 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 */

#include <ase/log/log.hpp>
#include <ase/log/log_lifecycle.hpp>
#include <ase/tests/acceptance_criterion.hpp>
#include <ase/tests/acceptance_measure.hpp>
#include <ase/tests/acceptance_outcome.hpp>
#include <ase/tests/acceptance_property.hpp>
#include <ase/tests/acceptance_verdict.hpp>
#include <ase/utils/boot_clock.hpp>

#include <doctest/doctest.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include <csignal>

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

namespace acc = ase::tests::acceptance;

const char* const PROGRAM_SOURCE = "core/ase-log/tests/test_log_acceptance.cpp";
constexpr int PIPE_PAGE_BYTES = 4096;          // the smallest pipe buffer Linux grants: the file fills at once
constexpr double LOST_LINE_CALL_S = 1.0;       // a line missing from the file counts as a call of one second
constexpr float SAMPLE_DT_S = 0.001f;          // the time axis of the trace: one sample per call
constexpr double SECONDS_PER_NANO = 1.0e-9;    // boot_nanos to seconds
constexpr int READ_CHUNK_BYTES = 65536;        // what the reader takes per read
constexpr int READER_POLL_MS = 50;             // one wait of the reader for new bytes
constexpr int READER_IDLE_MS = 2000;           // an empty pipe this long after the logging ended: nothing follows

/** The test sink of the callback: the lines are not judged here, only the file is. */
void ignore_line(const char* /*line*/, uint32_t /*len*/, int /*level*/, void* /*user*/) {}

/**
 * The reader of the pipe: waits stall_ms, then reads until the logger closed the file, or until the logging ended
 * and the pipe stayed empty for READER_IDLE_MS. The second end exists because the file stays open as long as
 * anything holds the logger; the reader never ends before the logging did, so no writer meets a closed pipe.
 */
void drain_pipe(int fd, int64_t stall_us, std::atomic<uint64_t>* read_bytes, const std::atomic<bool>* logging_done) {
    ::usleep(static_cast<useconds_t>(stall_us));
    std::vector<char> chunk(static_cast<size_t>(READ_CHUNK_BYTES));
    int idle_ms = 0;
    while (idle_ms < READER_IDLE_MS || !logging_done->load(std::memory_order_acquire)) {
        pollfd ready{fd, POLLIN, 0};
        const int events = ::poll(&ready, 1, READER_POLL_MS);
        const ssize_t got = events > 0 ? ::read(fd, chunk.data(), chunk.size()) : -1;
        if (got == 0) {
            return;  // every writer closed the file: the logger is gone
        }
        if (got > 0) {
            read_bytes->fetch_add(static_cast<uint64_t>(got), std::memory_order_relaxed);
            idle_ms = 0;
            continue;
        }
        idle_ms += READER_POLL_MS;
    }
}

/** AC-AVT-LOG-0001: the wall time of every info call of the standalone logger over a file that stands still. */
acc::Trace file_stalled(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    trace.dt = SAMPLE_DT_S;
    const auto lines = static_cast<uint32_t>(acc::param_of(params, "lines"));
    const auto line_bytes = static_cast<uint32_t>(acc::param_of(params, "line_bytes"));
    const auto stall_us = static_cast<int64_t>(acc::param_of(params, "stall_ms") * 1000.0f);
    const bool error_every = acc::param_of(params, "error_every") > 0.5f;
    if (lines == 0u || line_bytes == 0u || stall_us <= 0) {
        return trace;
    }
    char folder_name[] = "/tmp/ase-log-acceptance-XXXXXX";
    const char* folder = ::mkdtemp(folder_name);
    if (folder == nullptr) {
        return trace;
    }
    const std::string fifo = std::string(folder) + "/stalled.log";
    if (::mkfifo(fifo.c_str(), 0600) != 0) {
        return trace;
    }
    // the reader opens first and without blocking, so the logger's open finds it; one page of buffer fills at once
    const int reader = ::open(fifo.c_str(), O_RDONLY | O_NONBLOCK);
    if (reader < 0) {
        return trace;
    }
    (void)::fcntl(reader, F_SETPIPE_SZ, PIPE_PAGE_BYTES);
    ase::log::init_tui_standalone("ase-log-acceptance", "TEST", fifo, &ignore_line, nullptr);
    std::atomic<uint64_t> read_bytes{0u};
    std::atomic<bool> logging_done{false};
    std::thread drainer(drain_pipe, reader, stall_us, &read_bytes, &logging_done);
    const std::string body(line_bytes, 'x');
    for (uint32_t i = 0u; i < lines; ++i) {
        const int64_t start_ns = ase::utils::boot_nanos();
        if (error_every) {
            ase::log::error("{} {}", i, body);  // the counter probe: an error line waits until it is in the file
        } else {
            ase::log::info("{} {}", i, body);
        }
        const int64_t took_ns = ase::utils::boot_nanos() - start_ns;
        acc::record(trace, "call_s", static_cast<float>(static_cast<double>(took_ns) * SECONDS_PER_NANO));
    }
    // every line has to stand in the file once the logger is gone: shutdown releases the file, the reader sees its end
    ase::log::shutdown();
    logging_done.store(true, std::memory_order_release);
    drainer.join();
    (void)::close(reader);
    (void)::unlink(fifo.c_str());
    (void)::rmdir(folder);
    const uint64_t numbered = static_cast<uint64_t>(lines) * (static_cast<uint64_t>(line_bytes) + 1u);
    if (read_bytes.load(std::memory_order_relaxed) < numbered) {
        acc::record(trace, "call_s", static_cast<float>(LOST_LINE_CALL_S));
    }
    MESSAGE("file_stalled lines " << lines << " line_bytes " << line_bytes << " stall_us " << stall_us
                                  << " error_every " << error_every << " read " << read_bytes.load()
                                  << " bytes, at least " << numbered << " expected");
    return trace;
}

acc::Scenario scenario_named(const std::string& name) {
    if (name == "file_stalled") return file_stalled;
    return {};
}

}  // namespace

TEST_CASE("usecase:101687: every acceptance criterion of ase-log holds, breaks under its counter probe and holds for every draw") {
    // a write into a pipe whose reader has gone ends in EPIPE instead of ending the program before its verdict
    (void)std::signal(SIGPIPE, SIG_IGN);
    const std::vector<acc::Criterion> criteria = acc::load_criteria(ASE_LOG_ACCEPTANCE_DIR);
    REQUIRE(!criteria.empty());
    std::vector<acc::Outcome> outcomes(criteria.size());
    std::vector<acc::Outcome> unfinished(criteria.size());
    for (acc::Outcome& outcome : unfinished) {
        outcome.fault = "the run did not finish: ended by the ctest timeout or a crash before its verdict";
    }
    const std::string pending =
        acc::write_verdict(ASE_LOG_ACCEPTANCE_DIR, "ase-log", ASE_ACCEPTANCE_BUILD, criteria, unfinished);
    CHECK_MESSAGE(pending.empty(), "the red verdict before the run did not land: " << pending);
    for (uint32_t i = 0u; i < criteria.size(); ++i) {
        const acc::Criterion& criterion = criteria[i];
        CAPTURE(criterion.file);
        CHECK_MESSAGE(criterion.fault.empty(), criterion.fault);
        if (!criterion.fault.empty()) {
            continue;
        }
        const acc::Scenario scenario = scenario_named(criterion.scenario);
        CHECK_MESSAGE(static_cast<bool>(scenario), "no scenario " << criterion.scenario << " in ase-log");
        if (!scenario) {
            outcomes[i].fault = "no scenario " + criterion.scenario + " in ase-log";
            outcomes[i].fault_source = PROGRAM_SOURCE;
            continue;
        }
        outcomes[i] = acc::assess(criterion, scenario);
        const acc::Outcome& outcome = outcomes[i];
        MESSAGE(criterion.id << " [" << criterion.state << "] nominal: " << outcome.nominal.detail
                             << " · counter: " << outcome.counter.detail << " · draws "
                             << std::string(outcome.property_held ? "held" : "FAILED"));
        CHECK_MESSAGE(outcome.fault.empty(), criterion.id << " cannot be judged: " << outcome.fault);
        if (criterion.state != "active") {
            continue;
        }
        CHECK_MESSAGE(outcome.nominal.passed, criterion.id << " does not hold: " << outcome.nominal.detail);
        CHECK_MESSAGE(outcome.counter_broke, criterion.id << " cannot see its fault: " << outcome.counter.detail);
        CHECK_MESSAGE(outcome.property_held, criterion.id << " fails for a drawn parameter set");
    }
    const std::string written =
        acc::write_verdict(ASE_LOG_ACCEPTANCE_DIR, "ase-log", ASE_ACCEPTANCE_BUILD, criteria, outcomes);
    CHECK_MESSAGE(written.empty(), "the verdict did not land: " << written);
}
