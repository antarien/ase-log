#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        log_fold.hpp
 * @design      DSGN_016
 * @brief       The folded warning: one categorized line per change of a state class, with its whole run
 * @description A state that holds over many passes (a probe answered without quad, a body without its mass) is
 *              written once at its entry, once at every change of its count and once at its end, never once per
 *              pass (PLAN_ASE_VIVARIUM_PHASE_13_LOG, register F1902). The passes between two lines are compacted to
 *              a count, and that one line carries everything the folded lines carried: the last case whole (owner
 *              and subject), the count against its population and the passes the run lasted. The categorized forms
 *              of log.hpp hold at most owner, subject, count and population; the passes would take a second line,
 *              and two lines per change are the flood the fold removes. The form stands in its own header so that
 *              only a fold system includes it: log.hpp is held by every unit of the tree, and a form added there
 *              rebuilds all of them (the same cut as log_quota.hpp and log_lifecycle.hpp).
 *
 * @module      ase-log
 * @layer       1 (Core)
 * @category    error/logging
 * @usecase     usecase:101673 - fold a repeated warning
 * @actor       Engine Log Keeper
 * @created     2026-12-05
 * @modified    2026-12-05
 * @version     00.00.00.00001 [seed]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * CORE INFRASTRUCTURE COMPLIANCE
 *
 * [ ] NOT an ECS Component or System
 * [ ] Layer dependencies correct (L0: no ASE deps, L1: L0 only)
 * [ ] No global mutable state (constexpr/const only)
 * [ ] No singletons or static mutable variables
 * [ ] Thread-safe by design (pure functions or explicit mutex)
 * [ ] All public functions documented with @brief, @param, @return
 * [ ] constexpr where possible (compile-time evaluation)
 * [ ] noexcept where possible (no-throw guarantee)
 * [ ] [[nodiscard]] on functions returning values
 * [ ] No magic numbers (use named constants)
 * [ ] No implicit conversions (use explicit constructors)
 * [ ] Header-only OR header+cpp pattern (not mixed)
 * [ ] Include guards via #pragma once
 * [ ] Namespace matches module: ase::{module}
 * [ ] No circular dependencies
 * [ ] No macros (except include guards) - use constexpr/templates
 * [ ] API stable (changes require version bump)
 */

#include <ase/log/log.hpp>

#include <cstdint>

namespace ase::log {

/**
 * @brief Categorized warning of a folded state class: the last case, its count against the population, and the run.
 * @param cat        WRN::CAT category of the folded line
 * @param system     the system whose state the line folds
 * @param owner      the entity of the last case (a probe)
 * @param subject    the entity that case belongs to (its body)
 * @param value_id   the value the state is about
 * @param count      members of the class at this change (0 at the end)
 * @param population members the class is counted against
 * @param passes     passes the run has lasted at this change
 */
inline void warn(uint32_t cat, const char* system, uint32_t owner, uint32_t subject, const char* value_id,
                 float count, float population, uint32_t passes) {
    if (internal::logger_slot()) {
        internal::logger_slot()->warn("[{}] {}: owner={}, subject={}, value_id='{}', count={} of {}, passes={}. {}{}",
            system, detail::get_wrn_cat_name(cat), owner, subject, value_id, count, population, passes,
            detail::get_wrn_cat_short(cat), detail::get_wrn_cat_tail(cat));
    }
}

}  // namespace ase::log
