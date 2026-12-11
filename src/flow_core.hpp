#pragma once

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace flow {

constexpr double kDiffusivity = 0.2;
constexpr double kPumpCoefficient = 0.04;
constexpr int kFineN = 64;
constexpr int kCoarseN = 32;

struct SimConfig {
    int n = kFineN;
    double q = 0.78;
    double U = 0.8;
    double tau = 1.5;
    double s0 = 1.0;
    double E0 = 0.0;
    const std::vector<double>* c0 = nullptr;
    double cflSafety = 0.95;
    bool keepField = false;
};

struct SimResult {
    int n = 0;
    int steps = 0;
    double q = 0, U = 0, tau = 0;
    double deltaE = 0.0;
    double totalE = 0.0;
    double s = 1.0;
    double cMin = 1.0;
    double cMinFinal = 1.0;
    double cMinTime = 0.0;
    int cMinI = 0, cMinJ = 0;
    double tankInventory = 3.0;
    double concentration = 1.0;
    double reactionIntegral = 0.0;
    double conservationError = 0.0;
    double elapsedMs = 0.0;
    std::vector<double> c;
};

// Cell-centred finite-volume discretisation of the specified felt/tank model.
// The x=0 lower-half Danckwerts flux is imposed as the total incoming flux
// 2 q s; x=1 has zero diffusive gradient and the remaining walls are Neumann.
inline SimResult simulate(const SimConfig& cfg) {
    using clock = std::chrono::steady_clock;
    const auto tStart = clock::now();

    const int N = cfg.n;
    const double h = 1.0 / static_cast<double>(N);
    const double D = kDiffusivity;
    const double q = cfg.q;
    const double U = cfg.U;
    const double T = cfg.tau;

    // Forward Euler is positive/stable when the combined advection/diffusion/
    // reaction coefficient is below one.  The safety factor keeps a margin.
    const double aMax = (1.4 - U) * 3.0;
    const double rateMax = 2.0 * q / h + 4.0 * D / (h * h) + aMax + 1e-30;
    double dt = cfg.cflSafety / rateMax;
    int steps = std::max(1, static_cast<int>(std::ceil(T / dt - 1e-12)));
    dt = T / static_cast<double>(steps);

    std::vector<double> c(N * N, 1.0), next(N * N);
    if (cfg.c0 != nullptr) c = *cfg.c0;

    double initialC = 0.0;
    double cMin = 1e100;
    for (int j = 0; j < N; ++j) {
        for (int i = 0; i < N; ++i) {
            const double v = c[j * N + i];
            initialC += v * h * h;
            cMin = std::min(cMin, v);
        }
    }

    double s = cfg.s0;
    double E = cfg.E0;
    double reactionIntegral = 0.0;
    double cMinTime = 0.0;
    int cMinI = 0, cMinJ = 0;

    auto id = [N](int i, int j) { return j * N + i; };

    for (int step = 0; step < steps; ++step) {
        const double sOld = s;
        double reactionRate = 0.0;
        double outlet = 0.0;

        // One fused pass: accumulate integrals and advance every cell.
        for (int j = 0; j < N; ++j) {
            const bool lower = (j < N / 2);
            const double k = lower ? 1.0 : 3.0;
            const double a = (1.4 - U) * k;
            const double v = lower ? 2.0 * q : 0.0;
            const double westBoundaryFlux = lower ? 2.0 * q * sOld : 0.0;

            for (int i = 0; i < N; ++i) {
                const int idx = id(i, j);
                const double cc = c[idx];

                reactionRate += a * cc * h * h;
                if (i == N - 1 && lower) outlet += 2.0 * q * cc * h;

                double fluxWest;
                if (i == 0) {
                    fluxWest = westBoundaryFlux;
                } else {
                    const double cl = c[id(i - 1, j)];
                    fluxWest = v * cl - D * (cc - cl) / h;
                }

                double fluxEast;
                if (i == N - 1) {
                    // Zero normal diffusive derivative at x=1; advective outflow remains.
                    fluxEast = v * cc;
                } else {
                    const double cr = c[id(i + 1, j)];
                    fluxEast = v * cc - D * (cr - cc) / h;
                }

                double fluxSouth;
                if (j == 0) {
                    fluxSouth = 0.0;
                } else {
                    const double cs = c[id(i, j - 1)];
                    fluxSouth = -D * (cc - cs) / h;
                }

                double fluxNorth;
                if (j == N - 1) {
                    fluxNorth = 0.0;
                } else {
                    const double cn = c[id(i, j + 1)];
                    fluxNorth = -D * (cn - cc) / h;
                }

                const double xDerivative = -(fluxEast - fluxWest) / h;
                const double yDerivative = -(fluxNorth - fluxSouth) / h;
                double value = cc + dt * (xDerivative + yDerivative - a * cc);
                if (!std::isfinite(value)) value = 0.0; // defensive; stable regimes prevent this

                next[idx] = value;
                if (value < cMin) {
                    cMin = value;
                    cMinTime = (step + 1) * dt;
                    cMinI = i;
                    cMinJ = j;
                }
            }
        }

        reactionIntegral += dt * reactionRate;
        c.swap(next);

        // Tank and energy updates use the same old-time integrals/fluxes that
        // enter the conservative cell update, giving machine-scale balance.
        s += dt * (outlet - q * sOld) / 2.0;
        E += dt * (U * reactionRate - kPumpCoefficient * q * q);
    }

    double finalC = 0.0;
    double finalMin = 1e100;
    for (double value : c) {
        finalC += value * h * h;
        finalMin = std::min(finalMin, value);
    }

    SimResult r;
    r.n = N;
    r.steps = steps;
    r.q = q;
    r.U = U;
    r.tau = T;
    r.totalE = E;
    r.deltaE = E - cfg.E0;
    r.s = s;
    r.cMin = cMin;
    r.cMinFinal = finalMin;
    r.cMinTime = cMinTime;
    r.cMinI = cMinI;
    r.cMinJ = cMinJ;
    r.concentration = finalC;
    r.tankInventory = 2.0 * s + finalC;
    r.reactionIntegral = reactionIntegral;
    r.conservationError = std::fabs((2.0 * cfg.s0 + initialC - r.tankInventory) - reactionIntegral);
    r.elapsedMs = std::chrono::duration<double, std::milli>(clock::now() - tStart).count();
    if (cfg.keepField) r.c = std::move(c);
    return r;
}

inline std::vector<double> downsample64To32(const std::vector<double>& fine) {
    std::vector<double> coarse(kCoarseN * kCoarseN, 1.0);
    for (int j = 0; j < kCoarseN; ++j) {
        for (int i = 0; i < kCoarseN; ++i) {
            double sum = 0.0;
            for (int dj = 0; dj < 2; ++dj) {
                for (int di = 0; di < 2; ++di) {
                    sum += fine[(2 * j + dj) * kFineN + (2 * i + di)];
                }
            }
            coarse[j * kCoarseN + i] = sum / 4.0;
        }
    }
    return coarse;
}

struct ConsoleState {
    double E = 0.0;
    double s = 1.0;
    std::vector<double> c64 = std::vector<double>(kFineN * kFineN, 1.0);
};

struct EvalPoint {
    double q = 0.0;
    SimResult r;
    bool feasible = false;
    bool positive = false;
};

struct OptimizeResult {
    bool accepted = false;
    bool valid = true;
    std::string status = "not_run";
    std::string message;
    double m = 0.16, U = 0.8, tau = 1.5;
    double qStar = std::numeric_limits<double>::quiet_NaN();
    double qConstraint = std::numeric_limits<double>::quiet_NaN();
    double qEconomic = std::numeric_limits<double>::quiet_NaN();
    SimResult fine;
    SimResult coarse;
    std::vector<EvalPoint> coarseScan;
    std::vector<EvalPoint> fineTrace;
    int fineEvaluations = 0;
    double elapsedMs = 0.0;
};

inline bool validParameters(double m, double U, double tau) {
    return std::isfinite(m) && m > 0.0 && m <= 0.8 &&
           std::isfinite(U) && U >= 0.5 && U <= 1.4 &&
           std::isfinite(tau) && tau > 0.0 && tau <= 2.0;
}

inline OptimizeResult optimizeScenario(const ConsoleState& state, double m, double U, double tau) {
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    OptimizeResult out;
    out.m = m; out.U = U; out.tau = tau;

    if (!validParameters(m, U, tau)) {
        out.valid = false;
        out.accepted = false;
        out.status = "invalid_parameters";
        out.message = "要求 0<m<=0.8、0.5<=U<=1.4、0<tau<=2。";
        out.elapsedMs = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
        return out;
    }

    const std::vector<double> c32 = downsample64To32(state.c64);
    const double feasibilityTol = 1e-9;
    const double golden = (std::sqrt(5.0) - 1.0) / 2.0;

    auto makeCoarseConfig = [&](double q) {
        SimConfig cfg;
        cfg.n = kCoarseN;
        cfg.q = q;
        cfg.U = U;
        cfg.tau = tau;
        cfg.s0 = state.s;
        cfg.E0 = 0.0;
        cfg.c0 = &c32;
        cfg.keepField = false;
        return cfg;
    };

    auto makeFineConfig = [&](double q, bool useStateE = false, bool keep = false) {
        SimConfig cfg;
        cfg.n = kFineN;
        cfg.q = q;
        cfg.U = U;
        cfg.tau = tau;
        cfg.s0 = state.s;
        cfg.E0 = useStateE ? state.E : 0.0;
        cfg.c0 = &state.c64;
        cfg.keepField = keep;
        return cfg;
    };

    // Global coarse map on q in [0,4] with 0.1 spacing.  It locates the smooth
    // economic basin and the starvation/feasibility bracket.
    int bestCoarse = 0;
    for (int k = 0; k <= 40; ++k) {
        const double q = k * 0.1;
        SimResult r = simulate(makeCoarseConfig(q));
        EvalPoint p;
        p.q = q;
        p.r = r;
        p.feasible = (r.cMin >= m - feasibilityTol);
        p.positive = (r.deltaE > 0.0);
        out.coarseScan.push_back(std::move(p));
        if (r.deltaE > out.coarseScan[bestCoarse].r.deltaE) bestCoarse = k;
    }

    auto runFine = [&](double q) -> EvalPoint {
        EvalPoint p;
        p.q = q;
        p.r = simulate(makeFineConfig(q, false, false));
        p.feasible = (p.r.cMin >= m - feasibilityTol);
        p.positive = (p.r.deltaE > 0.0);
        out.fineTrace.push_back(EvalPoint{p});
        ++out.fineEvaluations;
        return p;
    };

    auto finishRejection = [&](const std::string& status, const std::string& message) -> OptimizeResult {
        out.accepted = false;
        out.valid = true;
        out.status = status;
        out.message = message;
        out.elapsedMs = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
        return out;
    };

    // Cheap 32-order golden refinement of the economic peak.  The expensive
    // 64-order search is then restricted to a narrow local refine or a short
    // feasibility bisection.
    double c32Lo = (bestCoarse > 0 ? out.coarseScan[bestCoarse - 1].q : 0.0);
    double c32Hi = (bestCoarse < 40 ? out.coarseScan[bestCoarse + 1].q : 4.0);
    if (c32Hi - c32Lo < 1e-8) {
        c32Lo = std::max(0.0, out.coarseScan[bestCoarse].q - 0.1);
        c32Hi = std::min(4.0, out.coarseScan[bestCoarse].q + 0.1);
    }

    SimResult bestC32 = out.coarseScan[bestCoarse].r;
    auto considerC32 = [&](const SimResult& r) {
        if (r.deltaE > bestC32.deltaE) bestC32 = r;
    };
    double cg1 = c32Hi - golden * (c32Hi - c32Lo);
    double cg2 = c32Lo + golden * (c32Hi - c32Lo);
    SimResult cr1 = simulate(makeCoarseConfig(cg1));
    SimResult cr2 = simulate(makeCoarseConfig(cg2));
    considerC32(cr1);
    considerC32(cr2);
    for (int it = 0; it < 6; ++it) {
        if (cr1.deltaE > cr2.deltaE) {
            c32Hi = cg2;
            cg2 = cg1;
            cr2 = cr1;
            cg1 = c32Hi - golden * (c32Hi - c32Lo);
            cr1 = simulate(makeCoarseConfig(cg1));
            considerC32(cr1);
        } else {
            c32Lo = cg1;
            cg1 = cg2;
            cr1 = cr2;
            cg2 = c32Lo + golden * (c32Hi - c32Lo);
            cr2 = simulate(makeCoarseConfig(cg2));
            considerC32(cr2);
        }
    }
    out.qEconomic = bestC32.q;

    int firstFeasibleCoarse = -1;
    for (size_t k = 0; k < out.coarseScan.size(); ++k) {
        if (out.coarseScan[k].feasible) {
            firstFeasibleCoarse = static_cast<int>(k);
            break;
        }
    }

    EvalPoint chosenFine;
    bool haveChosen = false;
    double qRootFine = std::numeric_limits<double>::quiet_NaN();

    if (firstFeasibleCoarse < 0) {
        // The coarse map predicts starvation everywhere; confirm q=4 on the
        // fine grid before declaring the request impossible.
        EvalPoint fine4 = runFine(4.0);
        if (!fine4.feasible) {
            return finishRejection("no_feasible_q",
                                    "q∈[0,4] 内全程最低浓度仍低于 m；按规则拒收并保留原态。");
        }

        EvalPoint fine0 = runFine(0.0);
        if (fine0.feasible) {
            qRootFine = 0.0;
            chosenFine = fine0;
            haveChosen = true;
        } else {
            double loQ = 0.0, hiQ = 4.0;
            EvalPoint loP = fine0, hiP = fine4;
            for (int it = 0; it < 6; ++it) {
                const double mid = 0.5 * (loQ + hiQ);
                EvalPoint midP = runFine(mid);
                if (midP.feasible) { hiQ = mid; hiP = midP; }
                else { loQ = mid; loP = midP; }
            }
            qRootFine = hiQ;
            chosenFine = hiP;
            haveChosen = true;
        }
        out.qConstraint = qRootFine;
    } else if (bestC32.cMin >= m - feasibilityTol && bestC32.deltaE > 0.0) {
        // The cheap optimum is feasible.  Refine the economic peak on the fine
        // grid inside a narrow multi-fidelity bracket.
        double fLo = std::max(0.0, bestC32.q - 0.06);
        double fHi = std::min(4.0, bestC32.q + 0.06);
        if (fHi - fLo < 0.02) {
            fLo = std::max(0.0, bestC32.q - 0.01);
            fHi = std::min(4.0, bestC32.q + 0.01);
        }

        const size_t traceBegin = out.fineTrace.size();
        double fg1 = fHi - golden * (fHi - fLo);
        double fg2 = fLo + golden * (fHi - fLo);
        EvalPoint fp1 = runFine(fg1);
        EvalPoint fp2 = runFine(fg2);
        for (int it = 0; it < 3; ++it) {
            if (fp1.r.deltaE > fp2.r.deltaE) {
                fHi = fg2;
                fg2 = fg1;
                fp2 = fp1;
                fg1 = fHi - golden * (fHi - fLo);
                fp1 = runFine(fg1);
            } else {
                fLo = fg1;
                fg1 = fg2;
                fp1 = fp2;
                fg2 = fLo + golden * (fHi - fLo);
                fp2 = runFine(fg2);
            }
        }

        size_t bestPhase = traceBegin;
        for (size_t k = traceBegin + 1; k < out.fineTrace.size(); ++k) {
            if (out.fineTrace[k].r.deltaE > out.fineTrace[bestPhase].r.deltaE) bestPhase = k;
        }
        chosenFine = out.fineTrace[bestPhase];
        out.qEconomic = chosenFine.q;

        if (chosenFine.feasible && chosenFine.positive) haveChosen = true;
        // If the narrow fine refinement touches starvation, fall through to
        // the explicit constraint-root search below.
    }

    if (!haveChosen) {
        double loQ, hiQ;
        EvalPoint loP, hiP;
        if (firstFeasibleCoarse == 0) {
            loQ = hiQ = 0.0;
            hiP = runFine(0.0);
            loP = hiP;
        } else if (firstFeasibleCoarse > 0) {
            loQ = out.coarseScan[firstFeasibleCoarse - 1].q;
            hiQ = out.coarseScan[firstFeasibleCoarse].q;
            loP = runFine(loQ);
            hiP = runFine(hiQ);
            if (!hiP.feasible) {
                // A one-cell grid shift can make the fine endpoint miss m by a
                // tiny amount.  Expand the local crossing bracket before falling
                // back to the whole q range.
                hiQ = std::min(4.0, hiQ + 0.1);
                hiP = runFine(hiQ);
            }
            if (!hiP.feasible) {
                // Grid-level crossing mismatch: use the whole q range.
                loQ = 0.0;
                hiQ = 4.0;
                loP = runFine(0.0);
                hiP = runFine(4.0);
            }
        } else {
            loQ = 0.0;
            hiQ = 4.0;
            loP = runFine(0.0);
            hiP = runFine(4.0);
        }

        if (loP.feasible) {
            qRootFine = 0.0;
            chosenFine = loP;
        } else if (!hiP.feasible) {
            return finishRejection("no_feasible_q",
                                   "q∈[0,4] 内全程最低浓度仍低于 m；按规则拒收并保留原态。");
        } else {
            for (int it = 0; it < 3; ++it) {
                const double mid = 0.5 * (loQ + hiQ);
                EvalPoint midP = runFine(mid);
                if (midP.feasible) {
                    hiQ = mid;
                    hiP = midP;
                } else {
                    loQ = mid;
                    loP = midP;
                }
            }
            qRootFine = hiQ;
            chosenFine = hiP;
        }
        out.qConstraint = qRootFine;
        haveChosen = true;
    }

    if (!chosenFine.feasible || !chosenFine.positive) {
        return finishRejection("no_positive_energy",
                               "可行 q 上没有正的 ΔE；按规则拒收并保留原态。");
    }

    const double qStar = chosenFine.q;

    // Final deterministic runs: fine field is committed only after acceptance.
    SimConfig fineCfg = makeFineConfig(qStar, true, true);
    out.fine = simulate(fineCfg);
    SimConfig coarseCfg = makeCoarseConfig(qStar);
    out.coarse = simulate(coarseCfg);

    out.qStar = qStar;
    out.accepted = (out.fine.cMin >= m - feasibilityTol && out.fine.deltaE > 0.0);
    out.status = out.accepted ? "accepted" : "rejected";
    if (out.accepted) {
        out.message = "已求得满足全程 c≥m 且 ΔE 为正的最大收益配流；细格状态与累 E 已保存。";
    } else {
        out.status = "rejected";
        out.message = "最终细格校验未通过，已拒收并保留原态。";
    }
    out.elapsedMs = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
    return out;
}

} // namespace flow
