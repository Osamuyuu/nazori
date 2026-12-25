// NazoriDump subcommands of the note editor core (core/edit), its engine functions (core/engine/EngineEdits.cpp) and the
// planner's automatic layers; driven by tools/parity/check_edit.py. Contract (docs/edit.md):
//
//   edit_segment <in> <out>    edit.segment_notes (an, octave_spans, boundaries, config, keep)
//     in:  f0_hop_s, f0_cents, voicing_prob; feat_hop_s, voiced, semitones, classes (int8), energy, onset (n, 3);
//          duration_s, n_samples, sr; oct_t0 / oct_t1 / oct_period_s / oct_fold_cents (optional); bnd_t, bnd_kind
//          (0 split, 1 merge, 2 makeHard, 3 makeSoft; optional); keep_t0 / keep_t1 (optional: edit.kept_spans); or
//          edits_json: the boundary edits and the kept spans (keptSpans) of a TakeEdits; seg_<SegConfig field>
//          overrides; repeat; cancel (1: cancelled before it starts)
//     out: note_t0, note_t1, note_lead_in, note_tail, note_onset, note_centre, note_soft_before, note_soft_after,
//          note_origin, note_run, algorithm; run_a, run_b, run_t0, run_t1, run_lead, run_tail; cand_run, cand_pos,
//          cand_kind, cand_v1, cand_v2, cand_v3; L (10 ms); keep_t0, keep_t1; ms (best of repeat)
//   edit_ghosts <in> <out>     edit.ghost_notes: the edit_segment input of the reference plus offset_s, k_cents
//     out: ghost_u0, ghost_u1, ghost_centre
//   edit_layers <in> <out>     planner::buildPlan with PlanOptions::layers: the plan input of 'plan' (dump_plan.cpp)
//                              plus tgt_energy; builds the plan with layers off and on
//     out: plan_identical (1 when every output and debug value of the two plans is equal bit for bit), the layer
//          arrays under edit.AutomaticLayers' names (g_full, lo, hi, rigid, rigid_step, step_class, slow, fast, wp, ok,
//          voiced_t, c, r, energy, classes), step, feat_hop, gated, state, K, edges_present, edge_head_* / edge_tail_*,
//          out_time / shift_cents (the plan with layers on), ms_off / ms_on (best of repeat)
//   edit_compose <in> <out>    edit.apply_edits (plan, layers, notes, edits) on the Python's layers and notes
//     in:  the layers as lay_<name> (the names above), lay_step, lay_feat_hop, lay_gated, lay_K; p_<Params field>,
//          cfg_<PlanConfig field> (the layers' params / config); notes as note_*; edits_json (the TakeEdits JSON);
//          cmp_<ComposeConfig field>, seg_<SegConfig field> overrides; room_notes (optional: note indices for
//          note_free_room and attack_range); plan_out_time / plan_shift_cents (optional: AutomaticPlanView); repeat;
//          vary (1: the warm timed calls move the edit values, as a drag does); prepare (1: prepareWorkspace before
//          the first timed call, timed apart as ms_prepare)
//     out: identity, out_time, shift_cents, gain_lin (empty = none), gain_db, formant_cents / has_formant; edge_* (final
//          edges); bound, orphans (edit indices of the canonical edits), clamped (sorted), limit_note / limit_kind
//          (EditLimit::Kind) / limit_amount; bind_note_edit, bind_edit_note; sung_first / sung_last / sung_t0 / sung_t1;
//          held_k0 / held_k1 / held_strength / held_note; sigma_t, sigma_p, D, u_auto, shift_auto;
//          timing: released_note / released_side (0 end, 1 onset), anc_k / anc_wanted / anc_value / anc_hard / anc_note /
//          anc_kind (0 edge, 1 onset, 2 handle, 3 end, 4 held), counters, unplaced, timing_edited, weights, lo2, hi2,
//          att_note / att_k / att_value, atts_note / atts_speed (skipped), nh_note / nh_s (not held);
//          pitch: pitch_edited / pitch_p_auto / pitch_p_rec / pitch_p_final / pitch_raise, zones (n, 3), kappa_zones
//          (n, 3), shape_note / shape_cents, short_note / short_cents, nt_note / nt_step (no transition), lifted, delta;
//          speed_applies (per note), start_drift / start_vibrato (per note: start_percents on c + shift^A);
//          room_* and ar_* for room_notes; ms (best warm call), ms_cold (the first call: fresh workspace and result, or
//          the prepared workspace), ms_prepare, workspace_runs_checked (timed results equal to their reference bit for
//          bit; a mismatch is an error), workspace_other_layers (vary: 1 = the same workspace on layers with another
//          recording gives what no workspace gives, bit for bit; -1 without vary)
//   edit_engine <in> <out>     the engine's functions for the editor (core/Engine.h) on the edit_compose input, which must
//                              have plan_out_time / plan_shift_cents: automaticPlan, compose, describeNotes, noteFreeRoom,
//                              attackRange (of room_notes), correctPitch (the macro of edit_command), addTimeHandle
//                              (handle_note, handle_t, handle_u)
//     out: automatic_same (1: automaticPlan gives the given plan bit for bit), out_time, shift_cents, st_* (NoteState per
//          note), rm_* (NoteRoom), ar_* (AttackRange), macro_json, handle_json, ms_describe, ms_room, ms_attack
//   edit_codec <in> <out>      TakeEdits encode / hash / JSON / automatic part / shifted, XXH64, the archive blob
//     in:  edits_json; dt (shifted); xxh_data (uint8), xxh_offsets, xxh_lengths, xxh_seeds (int64 bit patterns);
//          blob_rate, blob_revision; fuzz_seed, fuzz_n
//     out: encoded (uint8), hash (int64 bit pattern), canonical_json, automatic_json, automatic_hash, shifted_json,
//          stored_json (shifted by dt and back, canonical each time: what an event that starts at dt reads back),
//          xxh (int64 bit patterns), blob (uint8), blob_roundtrip (1 = decode (blob) re-encodes to the same bytes),
//          check_edits (string, "" = passes), check_edits_p1, blob_format, blob_p1_status, for a given blob_in (the
//          Python's): blob_in_status / blob_in_p1_status / blob_in_json / blob_in_reencoded; fuzz_* counters
//          (truncations, bit flips, trailing byte, mutations with a recomputed checksum: every status counted; crash =
//          the process dies)
//   edit_command <in> <out>    the editor's commands (edit.split_command and the rest)
//     in:  command ("split" | "merge" | "reset" | "edit_notes" | "transition" | "time_handle" | "correct_pitch"),
//          edits_json, notes as note_*, t (split), i (note), bits (reset: NoteProp bits, 16383 = all); edit_notes: en_note /
//          en_bits / en_clear (NotePins per changed note) and en_<Python field name> (one value each); kappa (transition),
//          t_in / u_out (NaN = where it plays) (time_handle), centre_pct / drift_reduction_pct / target (0 semitone, 1
//          scale, 2 ghost) / has_mask / mask / tuning_cents / transition (NaN = none) / include_edited / selection_all /
//          selection / ghost_u0 / ghost_u1 / ghost_centre / out_time (correct_pitch), final_out_time (split, merge,
//          edit_notes: optional there; time_handle), final_shift (split, merge), f0_hop (split), the layers as for
//          edit_compose (split, merge, time_handle, correct_pitch), cmp_* / seg_* overrides; repeat
//     out: json (the canonical result), ms (best of repeat)
//   edit_keys <in> <out>       (P2) scales and keys: the scale table and key profiles; mask_tonic / mask_scale ->
//                              mask_out; custom_tonic / _offsets / _lengths / _values -> custom_out; snap_cents /
//                              snap_mask / snap_tuning -> snap_out; snapc_* -> snapc_out (snap_centre); key_centres /
//                              key_weights / key_offsets / key_lengths / key_tuning (NaN = estimate) / key_profile ->
//                              key_valid, key_tonic, key_mode, key_mask, key_tuning_out, key_score, key_est_tuning,
//                              key_rank_* (24 per set), key_top_* (3 per set), key_pcp (12 per set); the edit_segment
//                              input + notes -> stability (note_stability); ghost_* + ghost_stability -> gk_* (ghost_key)
//   edit_profile <in> <out>    the stages of applyEdits, and what the editor asks for besides, timed one by one on the
//                              edit_compose input (docs/edit.md 5)
//   edit_noref <in> <out>      edit.reference_free_plan: the edit_segment input of the target, p_*, cfg_*
//     out: out_time, shift_cents, rigid and the layer arrays as edit_layers
//
// Exit codes: 0 ok, 1 usage, 3 error (message on stderr).
#include "DumpTool.h"

#include "../core/edit/Compose.h"
#include "../core/edit/ComposeInternal.h"
#include "../core/edit/EditCodec.h"
#include "../core/edit/Notes.h"
#include "../core/edit/Scales.h"
#include "../core/engine/EngineInternal.h"
#include "../core/plan/Planner.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <random>
#include <string>

using namespace nazori;
using namespace nazori::dumptool;
using namespace nazori::edit;

namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

    std::vector<double> getVec (const io::ArrayDump& d, const std::string& name)
    {
        std::vector<double> v;
        d.getF64 (name, v);
        return v;
    }

    std::vector<int64_t> getI64 (const io::ArrayDump& d, const std::string& name)
    {
        std::vector<int64_t> v;
        d.getI64 (name, v);
        return v;
    }

    std::vector<uint8_t> getMask (const io::ArrayDump& d, const std::string& name)
    {
        std::vector<uint8_t> m;
        std::vector<int64_t> v;
        if (d.getI64 (name, v))
        {
            m.resize (v.size());
            for (size_t i = 0; i < v.size(); ++i)
                m[i] = v[i] != 0 ? 1 : 0;
        }
        return m;
    }

    std::vector<int8_t> getI8 (const io::ArrayDump& d, const std::string& name)
    {
        std::vector<int8_t> c;
        std::vector<int64_t> v;
        if (d.getI64 (name, v))
        {
            c.resize (v.size());
            for (size_t i = 0; i < v.size(); ++i)
                c[i] = (int8_t) v[i];
        }
        return c;
    }

    std::vector<uint8_t> getBytes (const io::ArrayDump& d, const std::string& name)
    {
        std::vector<uint8_t> b;
        if (const io::Array* a = d.find (name))
            if (a->dtype == io::DType::u8 || a->dtype == io::DType::i8 || a->dtype == io::DType::boolean)
                b = a->bytes;
        return b;
    }

    /** The arrays behind a SegInput. */
    struct SegStore
    {
        std::vector<double> f0Cents, voicingProb, semitones, energy, onset;
        std::vector<uint8_t> voiced;
        std::vector<int8_t> classes;
    };

    bool readSegInput (const io::ArrayDump& in, const std::string& p, SegInput& s, SegStore& st)
    {
        for (const char* n : { "f0_cents", "voicing_prob", "semitones", "classes", "energy", "onset", "voiced" })
        {
            if (! in.has (p + n))
            {
                std::fprintf (stderr, "input '%s%s' missing\n", p.c_str(), n);
                return false;
            }
        }
        st.f0Cents = getVec (in, p + "f0_cents");
        st.voicingProb = getVec (in, p + "voicing_prob");
        st.semitones = getVec (in, p + "semitones");
        st.energy = getVec (in, p + "energy");
        st.onset = getVec (in, p + "onset");
        st.voiced = getMask (in, p + "voiced");
        st.classes = getI8 (in, p + "classes");
        const size_t nf = st.classes.size();
        if (st.voicingProb.size() != st.f0Cents.size() || st.semitones.size() != nf || st.energy.size() != nf
            || st.voiced.size() != nf || st.onset.size() != 3 * nf)
        {
            std::fprintf (stderr, "segmentation input arrays differ in length\n");
            return false;
        }
        s.f0HopS = in.scalarF64 (p + "f0_hop_s", 0.0025);
        s.f0Cents = st.f0Cents.data();
        s.voicingProb = st.voicingProb.data();
        s.numF0Frames = st.f0Cents.size();
        s.featureHopS = in.scalarF64 (p + "feat_hop_s", 0.01);
        s.numFrames = nf;
        s.voiced = st.voiced.data();
        s.semitones = st.semitones.data();
        s.classes = st.classes.data();
        s.energy = st.energy.data();
        s.onset = st.onset.data();
        s.durationS = in.scalarF64 (p + "duration_s", 0.0);
        s.numSamples = in.scalarI64 (p + "n_samples", 0);
        s.sampleRate = in.scalarF64 (p + "sr", 0.0);
        return true;
    }

    std::vector<planner::OctaveSpan> readSpans (const io::ArrayDump& in, const std::string& p)
    {
        std::vector<planner::OctaveSpan> s;
        const auto t0 = getVec (in, p + "t0"), t1 = getVec (in, p + "t1"), per = getVec (in, p + "period_s"),
                   f = getVec (in, p + "fold_cents");
        for (size_t i = 0; i < t0.size() && i < t1.size() && i < per.size() && i < f.size(); ++i)
            s.push_back ({ t0[i], t1[i], per[i], f[i] });
        return s;
    }

    std::vector<BoundaryEdit> readBoundaries (const io::ArrayDump& in)
    {
        std::vector<BoundaryEdit> b;
        const auto t = getVec (in, "bnd_t");
        const auto k = getI64 (in, "bnd_kind");
        for (size_t i = 0; i < t.size() && i < k.size(); ++i)
            b.push_back ({ t[i], (BoundaryEdit::Kind) std::min<int64_t> (std::max<int64_t> (k[i], 0), 3) });
        return b;
    }

    std::vector<std::pair<double, double>> readKeep (const io::ArrayDump& in)
    {
        const auto t0 = getVec (in, "keep_t0"), t1 = getVec (in, "keep_t1");
        std::vector<std::pair<double, double>> k;
        for (size_t i = 0; i < t0.size() && i < t1.size(); ++i)
            k.push_back ({ t0[i], t1[i] });
        return k;
    }

    template <typename Config>
    bool readOverrides (const io::ArrayDump& in, const std::string& prefix, Config& cfg)
    {
        for (const auto& f : cfg.fields())
        {
            const std::string key = prefix + f.first;
            if (! in.has (key))
                continue;
            std::string err;
            if (! cfg.set (f.first, in.scalarF64 (key, f.second), &err))
            {
                std::fprintf (stderr, "%s\n", err.c_str());
                return false;
            }
        }
        return true;
    }

    planner::Params readParams (const io::ArrayDump& in)
    {
        planner::Params p;
        p.timingAmount = in.scalarF64 ("p_timing_amount", p.timingAmount);
        p.pitchAmount = in.scalarF64 ("p_pitch_amount", p.pitchAmount);
        p.detail = in.scalarF64 ("p_detail", p.detail);
        p.octaveAuto = in.scalarI64 ("p_octave_auto", 1) != 0;
        p.transposeSemitones = in.scalarF64 ("p_transpose_semitones", 0.0);
        p.transposeGivenAsInt = in.scalarI64 ("p_transpose_is_int", 1) != 0;
        p.matchUnisonOnly = in.scalarI64 ("p_match_unison_only", 0) != 0;
        p.maxShiftMs = in.scalarF64 ("p_max_shift_ms", p.maxShiftMs);
        p.timingToleranceMs = in.scalarF64 ("p_timing_tolerance_ms", p.timingToleranceMs);
        p.pitchToleranceCents = in.scalarF64 ("p_pitch_tolerance_cents", p.pitchToleranceCents);
        if (in.has ("p_flexibility"))
            p.flexibility = in.getString ("p_flexibility");
        p.protect = in.scalarI64 ("p_protect", 1) != 0;
        p.fineCents = in.scalarF64 ("p_fine_cents", 0.0);
        return p;
    }

    std::vector<Note> readNotes (const io::ArrayDump& in)
    {
        const auto t0 = getVec (in, "note_t0"), t1 = getVec (in, "note_t1"), li = getVec (in, "note_lead_in"),
                   ta = getVec (in, "note_tail"), on = getVec (in, "note_onset"), ce = getVec (in, "note_centre");
        const auto sb = getMask (in, "note_soft_before"), sa = getMask (in, "note_soft_after");
        const auto og = getI64 (in, "note_origin");
        std::vector<Note> notes (t0.size());
        for (size_t i = 0; i < t0.size(); ++i)
        {
            Note& n = notes[i];
            n.t0 = t0[i];
            n.t1 = i < t1.size() ? t1[i] : 0.0;
            n.leadIn = i < li.size() ? li[i] : 0.0;
            n.tail = i < ta.size() ? ta[i] : 0.0;
            n.onset = i < on.size() ? on[i] : n.t0;
            n.centre = i < ce.size() ? ce[i] : kNaN;
            n.softBefore = i < sb.size() && sb[i];
            n.softAfter = i < sa.size() && sa[i];
            n.origin = (uint8_t) (i < og.size() ? og[i] : 0);
        }
        return notes;
    }

    /** The layers from the Python (edit.AutomaticLayers' arrays under lay_<name>). */
    bool readLayers (const io::ArrayDump& in, AutomaticLayers& L)
    {
        L.gFull = getVec (in, "lay_g_full");
        L.n = L.gFull.size();
        L.step = in.scalarF64 ("lay_step", 0.001);
        L.lo = getVec (in, "lay_lo");
        L.hi = getVec (in, "lay_hi");
        L.rigid = getMask (in, "lay_rigid");
        if (L.rigid.empty())
            L.rigid.assign (L.n, 0);
        L.rigidStep = getMask (in, "lay_rigid_step");
        L.stepClass = getI8 (in, "lay_step_class");
        L.slow = getVec (in, "lay_slow");
        L.fast = getVec (in, "lay_fast");
        L.wp = getVec (in, "lay_wp");
        L.ok = getMask (in, "lay_ok");
        L.c = getVec (in, "lay_c");
        L.r = getVec (in, "lay_r");
        if (L.r.empty())
            L.r.assign (L.n, kNaN);
        L.voicedT = getMask (in, "lay_voiced_t");
        if (L.voicedT.empty())
        {
            L.voicedT.resize (L.c.size());
            for (size_t k = 0; k < L.c.size(); ++k)
                L.voicedT[k] = std::isfinite (L.c[k]) ? 1 : 0;
        }
        L.energy = getVec (in, "lay_energy");
        L.classes = getI8 (in, "lay_classes");
        L.featHop = in.scalarF64 ("lay_feat_hop", 0.01);
        L.gated = in.scalarI64 ("lay_gated", 0) != 0;
        L.noReference = in.scalarI64 ("lay_no_reference", 0) != 0;
        L.K = in.scalarF64 ("lay_K", 0.0);
        L.params = planner::validateParams (readParams (in));
        if (! readOverrides (in, "cfg_", L.config))
            return false;
        if (! L.consistent())
        {
            std::fprintf (stderr, "layers: inconsistent sizes\n");
            return false;
        }
        return true;
    }

    void addNotes (io::ArrayDump& out, const std::vector<Note>& notes)
    {
        std::vector<double> t0, t1, li, ta, on, ce;
        std::vector<uint8_t> sb, sa;
        std::vector<int64_t> og, run;
        for (const Note& n : notes)
        {
            t0.push_back (n.t0);
            t1.push_back (n.t1);
            li.push_back (n.leadIn);
            ta.push_back (n.tail);
            on.push_back (n.onset);
            ce.push_back (n.centre);
            sb.push_back (n.softBefore ? 1 : 0);
            sa.push_back (n.softAfter ? 1 : 0);
            og.push_back (n.origin);
            run.push_back (n.run);
        }
        out.add ("note_t0", t0);
        out.add ("note_t1", t1);
        out.add ("note_lead_in", li);
        out.add ("note_tail", ta);
        out.add ("note_onset", on);
        out.add ("note_centre", ce);
        out.addBool ("note_soft_before", sb);
        out.addBool ("note_soft_after", sa);
        out.add ("note_origin", og);
        out.add ("note_run", run);
    }

    void addLayers (io::ArrayDump& out, const AutomaticLayers& L)
    {
        out.add ("g_full", L.gFull);
        out.add ("lo", L.lo);
        out.add ("hi", L.hi);
        out.addBool ("rigid", L.rigid);
        out.addBool ("rigid_step", L.rigidStep);
        out.add ("step_class", L.stepClass);
        out.add ("slow", L.slow);
        out.add ("fast", L.fast);
        out.add ("wp", L.wp);
        out.addBool ("ok", L.ok);
        out.addBool ("voiced_t", L.voicedT);
        out.add ("c", L.c);
        out.add ("r", L.r);
        out.add ("energy", L.energy);
        out.add ("classes", L.classes);
        out.addScalar ("step", L.step);
        out.addScalar ("feat_hop", L.featHop);
        out.addScalarInt ("gated", L.gated ? 1 : 0);
        out.addString ("state", planner::toString (L.state));
        out.addScalarInt ("no_reference", L.noReference ? 1 : 0);
        out.addScalar ("K", L.K);
        out.addScalarInt ("edges_present", L.edgesPresent ? 1 : 0);
        for (int side = 0; side < 2; ++side)
        {
            const planner::EdgeReport& e = side == 0 ? L.edgeHead : L.edgeTail;
            const std::string p = side == 0 ? "edge_head_" : "edge_tail_";
            out.addScalar (p + "disp_before_ms", e.dispBeforeMs);
            out.addScalar (p + "silence_s", e.silenceS);
            out.addScalarInt (p + "in_sound", e.inSound ? 1 : 0);
            out.addScalar (p + "kappa", e.kappa);
            out.addScalar (p + "disp_after_ms", e.dispAfterMs);
            out.addScalar (p + "gap_s", e.gapS);
            out.addScalar (p + "lost_s", e.lostS);
        }
    }

    bool readEdits (const io::ArrayDump& in, TakeEdits& e)
    {
        if (! in.has ("edits_json"))
        {
            e = TakeEdits();
            return true;
        }
        std::string err;
        if (! fromJson (in.getString ("edits_json"), e, &err))
        {
            std::fprintf (stderr, "edits_json: %s\n", err.c_str());
            return false;
        }
        return true;
    }

    int64_t asI64 (uint64_t v) noexcept
    {
        int64_t x;
        std::memcpy (&x, &v, 8);
        return x;
    }
    uint64_t asU64 (int64_t v) noexcept
    {
        uint64_t x;
        std::memcpy (&x, &v, 8);
        return x;
    }

    // ---- equality of two plans (PlanResult and its debug), bit for bit (NaN == NaN)
    bool sameD (const std::vector<double>& a, const std::vector<double>& b)
    {
        if (a.size() != b.size())
            return false;
        return a.empty() || std::memcmp (a.data(), b.data(), a.size() * sizeof (double)) == 0;
    }
    template <typename T>
    bool sameV (const std::vector<T>& a, const std::vector<T>& b) { return a == b; }
    bool sameX (double a, double b) { return std::memcmp (&a, &b, sizeof (double)) == 0; }
    bool sameEdge (const planner::EdgeReport& a, const planner::EdgeReport& b)
    {
        return sameX (a.dispBeforeMs, b.dispBeforeMs) && sameX (a.silenceS, b.silenceS) && a.inSound == b.inSound
            && sameX (a.kappa, b.kappa) && sameX (a.dispAfterMs, b.dispAfterMs) && sameX (a.gapS, b.gapS)
            && sameX (a.lostS, b.lostS) && sameX (a.heldS, b.heldS);
    }
    bool samePlan (const planner::PlanResult& a, const planner::PlanResult& b, std::string& what)
    {
        auto bad = [&] (const char* w) { what = w; return false; };
        if (! sameD (a.outTime, b.outTime)) return bad ("out_time");
        if (! sameD (a.shiftCents, b.shiftCents)) return bad ("shift_cents");
        if (! sameV (a.rigid, b.rigid)) return bad ("rigid");
        if (! sameX (a.stepS, b.stepS) || ! sameX (a.edgeFadeS, b.edgeFadeS)) return bad ("step / edge_fade");
        const planner::PlanDebug& x = a.debug;
        const planner::PlanDebug& y = b.debug;
        if (x.state != y.state || ! sameX (x.matchedShare, y.matchedShare) || ! sameX (x.coveredShare, y.coveredShare)
            || x.nSoundFrames != y.nSoundFrames || x.nCoveredFrames != y.nCoveredFrames || x.phrases.size() != y.phrases.size())
            return bad ("gate");
        if (x.nMonotoneRepairs != y.nMonotoneRepairs || x.nSlopeClamped != y.nSlopeClamped
            || x.nWeightFlattened != y.nWeightFlattened || x.limitedPoints != y.limitedPoints
            || x.edgesPresent != y.edgesPresent || ! sameEdge (x.head, y.head) || ! sameEdge (x.tail, y.tail))
            return bad ("timing scalars");
        if (! sameX (x.K, y.K) || ! sameX (x.kOctave, y.kOctave) || x.kSource != y.kSource || x.nBoth != y.nBoth
            || x.nTrusted != y.nTrusted || x.nOctaveErr != y.nOctaveErr || x.nGrossGated != y.nGrossGated
            || x.nValid != y.nValid || x.nOctaveFoldedTgt != y.nOctaveFoldedTgt || x.nOctaveFoldedRef != y.nOctaveFoldedRef
            || x.nShortRunPoints != y.nShortRunPoints || x.nRestPoints != y.nRestPoints
            || x.nFragmentPoints != y.nFragmentPoints || x.nIntentional != y.nIntentional || x.nOk != y.nOk
            || ! sameX (x.transposeOnTopCents, y.transposeOnTopCents)
            || x.nOnsetHolds != y.nOnsetHolds || x.rigidSource != y.rigidSource
            || x.paramIssues != y.paramIssues)
            return bad ("pitch scalars");
        const std::vector<double>* da[] = { &x.weightTiming, &x.dWanted, &x.dWeighted, &x.dRigid, &x.gLimited, &x.cTgt,
                                            &x.rRef, &x.weightPitch, &x.gFull, &x.grossMedian, &x.ds, &a.shiftSlow,
                                            &a.shiftFast };
        const std::vector<double>* db[] = { &y.weightTiming, &y.dWanted, &y.dWeighted, &y.dRigid, &y.gLimited, &y.cTgt,
                                            &y.rRef, &y.weightPitch, &y.gFull, &y.grossMedian, &y.ds, &b.shiftSlow,
                                            &b.shiftFast };
        for (size_t i = 0; i < sizeof (da) / sizeof (da[0]); ++i)
            if (! sameD (*da[i], *db[i]))
                return bad ("debug arrays");
        const std::vector<uint8_t>* ma[] = { &x.ok, &x.both, &x.trusted, &x.foldT, &x.foldR, &x.octErr, &x.gross,
                                             &x.valid0, &x.validShort, &x.validRest, &x.valid, &x.far, &x.other,
                                             &x.on };
        const std::vector<uint8_t>* mb[] = { &y.ok, &y.both, &y.trusted, &y.foldT, &y.foldR, &y.octErr, &y.gross,
                                             &y.valid0, &y.validShort, &y.validRest, &y.valid, &y.far, &y.other,
                                             &y.on };
        for (size_t i = 0; i < sizeof (ma) / sizeof (ma[0]); ++i)
            if (! sameV (*ma[i], *mb[i]))
                return bad ("debug masks");
        return true;
    }
}

//==============================================================================
NAZORI_DUMP_COMMAND (dumpEditSegment, "edit_segment", "<in.nzd> <out.nzd>: edit.segment_notes (docs/edit.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    SegInput si;
    SegStore st;
    if (! readSegInput (in, "", si, st))
        return kError;
    SegConfig cfg;
    if (! readOverrides (in, "seg_", cfg))
        return kError;
    const std::vector<planner::OctaveSpan> spans = readSpans (in, "oct_");
    std::vector<BoundaryEdit> bnd = readBoundaries (in);
    std::vector<std::pair<double, double>> keep = readKeep (in);
    if (in.has ("edits_json"))
    {
        TakeEdits e;
        if (! readEdits (in, e))
            return kError;
        bnd = e.boundaries;
        keep = keptSpans (e);
    }
    const std::atomic<bool> cancel { in.scalarI64 ("cancel", 0) != 0 };
    const int64_t repeat = std::max<int64_t> (1, in.scalarI64 ("repeat", 1));
    NoteList nl;
    SegDebug dbg;
    std::string err;
    double best = std::numeric_limits<double>::infinity();
    for (int64_t r = 0; r < repeat; ++r)
    {
        Stopwatch sw;
        const bool ok = segmentNotes (si, spans, bnd, keep, nl, &err, cfg, &cancel, r == 0 ? &dbg : nullptr);
        best = std::min (best, sw.ms());
        if (! ok)
        {
            std::fprintf (stderr, "%s\n", err.c_str());
            return kError;
        }
    }
    out.addScalar ("ms", best);
    out.addScalarInt ("algorithm", nl.algorithm);
    addNotes (out, nl.notes);
    {
        std::vector<double> k0, k1;
        for (const auto& k : keep)
        {
            k0.push_back (k.first);
            k1.push_back (k.second);
        }
        out.add ("keep_t0", k0);
        out.add ("keep_t1", k1);
        std::vector<int64_t> ra, rb;
        std::vector<double> t0, t1, ld, tl;
        for (const auto& r : dbg.runs)
        {
            ra.push_back (r.a);
            rb.push_back (r.b);
            t0.push_back (r.t0);
            t1.push_back (r.t1);
            ld.push_back (r.lead);
            tl.push_back (r.tail);
        }
        out.add ("run_a", ra);
        out.add ("run_b", rb);
        out.add ("run_t0", t0);
        out.add ("run_t1", t1);
        out.add ("run_lead", ld);
        out.add ("run_tail", tl);
        std::vector<int64_t> cr, cp, ck;
        std::vector<double> v1, v2, v3;
        for (const auto& c : dbg.candidates)
        {
            cr.push_back (c.run);
            cp.push_back (c.pos);
            ck.push_back (c.kind);
            v1.push_back (c.v1);
            v2.push_back (c.v2);
            v3.push_back (c.v3);
        }
        out.add ("cand_run", cr);
        out.add ("cand_pos", cp);
        out.add ("cand_kind", ck);
        out.add ("cand_v1", v1);
        out.add ("cand_v2", v2);
        out.add ("cand_v3", v3);
        out.add ("L", dbg.L);
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpEditGhosts, "edit_ghosts", "<in.nzd> <out.nzd>: edit.ghost_notes (docs/edit.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    SegInput si;
    SegStore st;
    if (! readSegInput (in, "", si, st))
        return kError;
    SegConfig cfg;
    if (! readOverrides (in, "seg_", cfg))
        return kError;
    std::vector<GhostNote> g;
    std::string err;
    Stopwatch sw;
    if (! ghostNotes (si, readSpans (in, "oct_"), in.scalarF64 ("offset_s", 0.0), in.scalarF64 ("k_cents", 0.0), g,
                      &err, cfg))
    {
        std::fprintf (stderr, "%s\n", err.c_str());
        return kError;
    }
    out.addScalar ("ms", sw.ms());
    std::vector<double> u0, u1, c;
    for (const GhostNote& x : g)
    {
        u0.push_back (x.u0);
        u1.push_back (x.u1);
        c.push_back (x.centre);
    }
    out.add ("ghost_u0", u0);
    out.add ("ghost_u1", u1);
    out.add ("ghost_centre", c);
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpEditLayers, "edit_layers", "<in.nzd> <out.nzd>: planner::buildPlan with PlanOptions::layers "
                                                    "vs edit.automatic_layers (docs/edit.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    const std::vector<double> refF0 = getVec (in, "ref_f0_cents"), tgtF0 = getVec (in, "tgt_f0_cents");
    const std::vector<int8_t> classes = getI8 (in, "tgt_classes");
    const std::vector<double> energy = getVec (in, "tgt_energy");
    planner::TakeInput ref, tgt;
    ref.f0 = { in.scalarF64 ("ref_f0_hop_s", 0.0025), refF0.data(), refF0.size() };
    ref.durationS = in.scalarF64 ("ref_duration_s", 0.0);
    ref.numSamples = in.scalarI64 ("ref_n_samples", 0);
    ref.sampleRate = in.scalarF64 ("ref_sr", 0.0);
    tgt.f0 = { in.scalarF64 ("tgt_f0_hop_s", 0.0025), tgtF0.data(), tgtF0.size() };
    tgt.durationS = in.scalarF64 ("tgt_duration_s", 0.0);
    tgt.numSamples = in.scalarI64 ("tgt_n_samples", 0);
    tgt.sampleRate = in.scalarF64 ("tgt_sr", 0.0);
    tgt.featureHopS = in.scalarF64 ("tgt_feat_hop_s", 0.01);
    tgt.classes = classes.data();
    tgt.numFrames = classes.size();
    tgt.energy = energy.size() == classes.size() ? energy.data() : nullptr;
    const std::vector<double> tau = getVec (in, "al_tau"), conf = getVec (in, "al_confidence");
    const std::vector<uint8_t> cells = getMask (in, "al_rigid_cells");
    planner::AlignmentInput al;
    al.stepS = in.scalarF64 ("al_step_s", 0.001);
    al.tau = tau.data();
    al.size = tau.size();
    al.confidence = conf.data();
    al.confidenceSize = conf.size();
    al.octaveOffsetCents = in.scalarF64 ("al_octave_offset_cents", 0.0);
    al.hasRigidCells = in.has ("al_rigid_cells");
    al.rigidCells = cells.data();
    al.numRigidCells = cells.size();
    const planner::Params p = readParams (in);
    planner::PlanConfig cfg;
    if (! readOverrides (in, "cfg_", cfg))
        return kError;
    const std::vector<planner::OctaveSpan> refOct = readSpans (in, "ref_oct_"), tgtOct = readSpans (in, "tgt_oct_");
    const bool hasRefOct = in.has ("ref_oct_t0"), hasTgtOct = in.has ("tgt_oct_t0");
    const double offset = in.scalarF64 ("offset_s", 0.0);
    const int64_t repeat = std::max<int64_t> (1, in.scalarI64 ("repeat", 1));
    planner::PlanOptions optOff, optOn;
    optOff.debugArrays = optOn.debugArrays = in.scalarI64 ("debug_arrays", 1) != 0;
    optOn.layers = true;
    planner::PlanResult off, on;
    std::string err;
    double msOff = std::numeric_limits<double>::infinity(), msOn = msOff;
    for (int64_t r = 0; r < repeat; ++r)
    {
        Stopwatch s1;
        if (! planner::buildPlan (ref, tgt, al, p, offset, cfg, hasRefOct ? &refOct : nullptr,
                                  hasTgtOct ? &tgtOct : nullptr, off, &err, optOff))
        {
            std::fprintf (stderr, "%s\n", err.c_str());
            return kError;
        }
        msOff = std::min (msOff, s1.ms());
        Stopwatch s2;
        if (! planner::buildPlan (ref, tgt, al, p, offset, cfg, hasRefOct ? &refOct : nullptr,
                                  hasTgtOct ? &tgtOct : nullptr, on, &err, optOn))
        {
            std::fprintf (stderr, "%s\n", err.c_str());
            return kError;
        }
        msOn = std::min (msOn, s2.ms());
    }
    std::string what;
    const bool same = samePlan (off, on, what) && off.layers == nullptr && on.layers != nullptr;
    out.addScalarInt ("plan_identical", same ? 1 : 0);
    out.addString ("plan_difference", same ? "" : what);
    out.addScalar ("ms_off", msOff);
    out.addScalar ("ms_on", msOn);
    out.add ("out_time", on.outTime);
    out.add ("shift_cents", on.shiftCents);
    if (on.layers)
    {
        addLayers (out, *on.layers);
        out.addScalarInt ("layers_bytes", (int64_t) on.layers->memoryBytes());
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

namespace
{
    /** Equal sizes and equal bits (NaN and the sign of 0 included). */
    bool sameBits (const std::vector<double>& a, const std::vector<double>& b)
    {
        return a.size() == b.size() && (a.empty() || std::memcmp (a.data(), b.data(), a.size() * sizeof (double)) == 0);
    }

    /** The edits with every set centre, vibrato, onset_out and end_out value moved by an amount that grows with r, and
        the spans (t0, t1) unchanged: what the editor sends while a note is dragged. */
    TakeEdits variedEdits (const TakeEdits& e, int64_t r)
    {
        TakeEdits v = e;
        const double d = (double) r;
        for (NoteEdit& ne : v.notes)
        {
            if (ne.has (NoteProp::centre))
                ne.centre += 0.5 * d;
            if (ne.has (NoteProp::vibrato))
                ne.vibratoPct += d;
            if (ne.has (NoteProp::onsetOut))
                ne.onsetOut += 1e-4 * d;
            if (ne.has (NoteProp::endOut))
                ne.endOut += 1e-4 * d;
            if (ne.has (NoteProp::transitionIn))
                ne.transitionIn *= 1.0 + 0.01 * d;
            if (ne.has (NoteProp::attack))
                ne.attack *= 1.0 + 0.01 * d;
            if (ne.has (NoteProp::formant))
                ne.formantCents += d;
            if (ne.has (NoteProp::gain))
                ne.gainDb += 0.1 * d;
        }
        return v;
    }

    /** The value fields of NoteEdit by their Python names (edit.PROP_FIELDS without the flags). */
    struct ValueField
    {
        uint32_t bit;
        const char* name;
    };
    const ValueField kValueFields[] = {
        { NoteProp::centre, "centre" }, { NoteProp::drift, "drift_pct" }, { NoteProp::vibrato, "vibrato_pct" },
        { NoteProp::onsetOut, "onset_out" }, { NoteProp::endOut, "end_out" },
        { NoteProp::timingStrength, "timing_strength" }, { NoteProp::pitchStrength, "pitch_strength" },
        { NoteProp::detail, "detail" }, { NoteProp::transitionIn, "transition_in" }, { NoteProp::attack, "attack" },
        { NoteProp::gain, "gain_db" }, { NoteProp::formant, "formant_cents" },
    };

    /** A list of (note, value) as two arrays. */
    void addPairs (io::ArrayDump& out, const char* noteName, const char* valueName,
                   const std::vector<std::pair<int64_t, double>>& v)
    {
        std::vector<int64_t> n;
        std::vector<double> x;
        for (const auto& p : v)
        {
            n.push_back (p.first);
            x.push_back (p.second);
        }
        out.add (noteName, n);
        out.add (valueName, x);
    }

    /** AttackRange per asked note. */
    struct RangeOut
    {
        std::vector<uint8_t> ok, available;
        std::vector<double> v;

        void push (bool good, const AttackRange& r)
        {
            ok.push_back (good ? 1 : 0);
            available.push_back (r.available ? 1 : 0);
            for (double x : { r.alphaMin, r.alphaMax, r.alphaNow, r.attackEarliest, r.attackLatest, r.attackNow, r.attackTime })
                v.push_back (x);
        }
        void add (io::ArrayDump& out) const
        {
            out.addBool ("ar_ok", ok);
            out.addBool ("ar_available", available);
            out.addF64 ("ar", v.data(), { (int64_t) ok.size(), 7 });
        }
    };

    PitchMacro readMacro (const io::ArrayDump& in)
    {
        PitchMacro m;
        m.centrePct = in.scalarF64 ("centre_pct", 100.0);
        m.driftReductionPct = in.scalarF64 ("drift_reduction_pct", 0.0);
        m.target = (PitchMacro::Target) in.scalarI64 ("target", 0);
        m.hasMask = in.scalarI64 ("has_mask", 0) != 0;
        m.mask = (uint32_t) in.scalarI64 ("mask", 0xFFF);
        m.tuningCents = in.scalarF64 ("tuning_cents", 0.0);
        m.transition = in.scalarF64 ("transition", kNaN);
        m.includeEdited = in.scalarI64 ("include_edited", 0) != 0;
        return m;
    }

    std::vector<GhostNote> readGhosts (const io::ArrayDump& in)
    {
        const std::vector<double> u0 = getVec (in, "ghost_u0"), u1 = getVec (in, "ghost_u1"), c = getVec (in, "ghost_centre");
        std::vector<GhostNote> g;
        for (size_t i = 0; i < u0.size() && i < u1.size() && i < c.size(); ++i)
            g.push_back ({ u0[i], u1[i], c[i] });
        return g;
    }
}

NAZORI_DUMP_COMMAND (dumpEditCompose, "edit_compose", "<in.nzd> <out.nzd>: edit.apply_edits on given layers, notes "
                                                      "and edits (docs/edit.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    AutomaticLayers L;
    if (! readLayers (in, L))
        return kError;
    const std::vector<Note> notes = readNotes (in);
    TakeEdits edits;
    if (! readEdits (in, edits))
        return kError;
    ComposeConfig cc;
    SegConfig sc;
    if (! readOverrides (in, "cmp_", cc) || ! readOverrides (in, "seg_", sc))
        return kError;
    const int64_t repeat = std::max<int64_t> (1, in.scalarI64 ("repeat", 1));
    // the automatic plan's arrays (optional: AutomaticPlanView)
    const std::vector<double> planOut = getVec (in, "plan_out_time"), planShift = getVec (in, "plan_shift_cents");
    AutomaticPlanView pv;
    const bool usePlan = planOut.size() == L.n && planShift.size() == L.n;
    if (usePlan)
    {
        pv.outTime = planOut.data();
        pv.shiftCents = planShift.data();
        pv.n = L.n;
    }
    const bool vary = in.scalarI64 ("vary", 0) != 0;
    const bool prepare = in.scalarI64 ("prepare", 0) != 0;
    EditResult res;
    EditDebug dbg;
    std::string err;
    // the debug run first (it fills dbg; no workspace; not timed), then 'repeat' timed calls with one workspace and
    // result: the first fresh (cold: every array newly allocated, the decomposition cache empty), the others reusing
    // both (warm). With vary, warm call r composes the edits with their values moved by r (variedEdits: the editor's
    // drag loop, new values on every call); each warm result is then checked against the same edits composed without
    // a workspace (untimed). Every result must equal its reference bit for bit.
    if (! applyEdits (L, notes, edits, res, &err, cc, sc, &dbg, nullptr, usePlan ? &pv : nullptr))
    {
        std::fprintf (stderr, "%s\n", err.c_str());
        return kError;
    }
    double best = std::numeric_limits<double>::infinity(), first = 0.0, msPrepare = 0.0;
    int64_t checked = 0, otherLayers = -1;
    {
        ComposeWorkspace ws;
        EditResult timed, fresh;
        if (prepare)
        {
            Stopwatch sw;
            prepareWorkspace (L, notes, ws, sc, &timed);
            msPrepare = sw.ms();
        }
        for (int64_t r = 0; r < repeat; ++r)
        {
            const TakeEdits ed = vary && r > 0 ? variedEdits (edits, r) : edits;
            Stopwatch sw;
            const bool ok = applyEdits (L, notes, ed, timed, &err, cc, sc, nullptr, &ws, usePlan ? &pv : nullptr);
            const double ms = sw.ms();
            if (! ok)
            {
                std::fprintf (stderr, "%s\n", err.c_str());
                return kError;
            }
            if (r == 0)
                first = ms;
            else
                best = std::min (best, ms);
            const EditResult* ref = &res;
            if (vary && r > 0)
            {
                if (! applyEdits (L, notes, ed, fresh, &err, cc, sc, nullptr, nullptr, usePlan ? &pv : nullptr))
                {
                    std::fprintf (stderr, "%s\n", err.c_str());
                    return kError;
                }
                ref = &fresh;
            }
            // the workspace, its cache and the plan view change nothing
            if (! sameBits (timed.outTime, ref->outTime) || ! sameBits (timed.shiftCents, ref->shiftCents)
                || ! sameBits (timed.gainLin, ref->gainLin) || ! sameBits (timed.gainDb, ref->gainDb))
            {
                std::fprintf (stderr, "edit_compose: the workspace run %lld differs from its reference\n", (long long) r);
                return kError;
            }
            ++checked;
        }
        if (vary)
        {
            // the same workspace on layers whose recording differs (c + 0.5 c, energy x 1.01): every cached span misses
            // and its entry is replaced; the result must equal a composition without a workspace
            AutomaticLayers L2 = L;
            for (double& x : L2.c)
                x += 0.5;
            for (double& x : L2.energy)
                x *= 1.01;
            EditResult a2, b2;
            const bool okA = applyEdits (L2, notes, edits, a2, &err, cc, sc, nullptr, &ws, nullptr);
            const bool okB = applyEdits (L2, notes, edits, b2, &err, cc, sc, nullptr, nullptr, nullptr);
            otherLayers = (okA == okB && (! okA || (sameBits (a2.outTime, b2.outTime)
                                                     && sameBits (a2.shiftCents, b2.shiftCents)
                                                     && sameBits (a2.gainLin, b2.gainLin)))) ? 1 : 0;
        }
    }
    out.addScalar ("ms", repeat > 1 ? best : first);
    out.addScalar ("ms_cold", first);
    out.addScalar ("ms_prepare", msPrepare);
    out.addScalarInt ("workspace_runs_checked", checked);
    out.addScalarInt ("workspace_other_layers", otherLayers);
    out.addScalarInt ("used_plan", usePlan ? 1 : 0);
    out.addScalarInt ("identity", res.identity ? 1 : 0);
    out.add ("out_time", res.outTime);
    out.add ("shift_cents", res.shiftCents);
    out.add ("gain_lin", res.gainLin);
    out.add ("gain_db", res.gainDb);
    out.add ("formant_cents", res.formantCents);
    out.addScalarInt ("has_formant", res.formantCents.empty() ? 0 : 1);
    out.addScalar ("edge_head_disp_after_ms", res.edges.headDispAfterMs);
    out.addScalar ("edge_head_gap_s", res.edges.headGapS);
    out.addScalar ("edge_head_lost_s", res.edges.headLostS);
    out.addScalar ("edge_tail_disp_after_ms", res.edges.tailDispAfterMs);
    out.addScalar ("edge_tail_gap_s", res.edges.tailGapS);
    out.addScalar ("edge_tail_lost_s", res.edges.tailLostS);
    out.addScalarInt ("bound", res.report.bound);
    out.add ("clamped", res.report.clampedAnchors);
    if (! res.identity)
    {
        out.add ("orphans", dbg.binding.orphans());
        out.add ("bind_note_edit", dbg.binding.noteEdit);
        out.add ("bind_edit_note", dbg.binding.editNote);
        out.add ("sigma_t", dbg.fields.sigmaT);
        out.add ("sigma_p", dbg.fields.sigmaP);
        out.add ("D", dbg.fields.D);
        out.add ("u_auto", dbg.uAuto);
        out.add ("shift_auto", dbg.shiftAuto);
        out.add ("delta", dbg.pitch.delta);
        std::vector<int64_t> rn, rs;
        for (const auto& r : dbg.timing.released)
        {
            rn.push_back (r.first);
            rs.push_back (r.second);
        }
        out.add ("released_note", rn);
        out.add ("released_side", rs);
        std::vector<int64_t> ak, an, akd;
        std::vector<double> aw, av;
        std::vector<uint8_t> ah;
        for (const AnchorInfo& x : dbg.timing.anchors)
        {
            ak.push_back (x.k);
            aw.push_back (x.wanted);
            av.push_back (x.value);
            ah.push_back (x.hard ? 1 : 0);
            an.push_back (x.note);
            akd.push_back (x.kind);
        }
        out.add ("anc_k", ak);
        out.add ("anc_wanted", aw);
        out.add ("anc_value", av);
        out.addBool ("anc_hard", ah);
        out.add ("anc_note", an);
        out.add ("anc_kind", akd);
        out.addScalarInt ("projected_segments", dbg.timing.projectedSegments);
        out.addScalarInt ("copied_segments", dbg.timing.copiedSegments);
        out.addScalarInt ("neighbour_segments", dbg.timing.neighbourSegments);
        out.addScalarInt ("n_monotone_repairs", dbg.timing.nMonotoneRepairs);
        out.addScalar ("unplaced", dbg.timing.unplaced);
        out.add ("timing_edited", dbg.timing.timingEdited);
        out.add ("pitch_edited", dbg.pitch.edited);
        out.add ("pitch_p_auto", dbg.pitch.pAuto);
        out.add ("pitch_p_rec", dbg.pitch.pRec);
        out.add ("pitch_p_final", dbg.pitch.pFinal);
        std::vector<int64_t> z;
        for (const auto& zz : dbg.pitch.zones)
            z.insert (z.end(), zz.begin(), zz.end());
        out.addI64 ("zones", z.data(), { (int64_t) dbg.pitch.zones.size(), 3 });
        z.clear();
        for (const auto& zz : dbg.pitch.kappaZones)
            z.insert (z.end(), zz.begin(), zz.end());
        out.addI64 ("kappa_zones", z.data(), { (int64_t) dbg.pitch.kappaZones.size(), 3 });
        out.add ("pitch_raise", dbg.pitch.raise);
        addPairs (out, "shape_note", "shape_cents", dbg.pitch.shapeCentres);
        addPairs (out, "short_note", "short_cents", dbg.pitch.centreMissing);
        addPairs (out, "nt_note", "nt_step", dbg.pitch.noTransition);
        out.add ("lifted", dbg.pitch.lifted);
        std::vector<int64_t> atn, atk;
        std::vector<double> atv;
        for (const auto& at : dbg.timing.attack)
        {
            atn.push_back (at.note);
            atk.push_back (at.k);
            atv.push_back (at.value);
        }
        out.add ("att_note", atn);
        out.add ("att_k", atk);
        out.add ("att_value", atv);
        addPairs (out, "atts_note", "atts_speed", dbg.timing.attackSkipped);
        addPairs (out, "nh_note", "nh_s", dbg.timing.notHeld);
        out.add ("weights", dbg.timing.weights);
        out.add ("lo2", dbg.timing.lo2);
        out.add ("hi2", dbg.timing.hi2);
        std::vector<int64_t> ln, lk;
        std::vector<double> la;
        for (const EditLimit& x : res.report.limits)
        {
            ln.push_back (x.note);
            lk.push_back ((int64_t) x.kind);
            la.push_back (x.amount);
        }
        out.add ("limit_note", ln);
        out.add ("limit_kind", lk);
        out.add ("limit_amount", la);
        // the pieces the composition is made of
        const TakeEdits& ed = dbg.canonicalEdits;
        const std::vector<SungNote> sung = asSung (notes, ed, dbg.binding);
        std::vector<int64_t> i0, i1, i2;
        std::vector<double> x0, x1;
        for (const SungNote& s : sung)
        {
            i0.push_back (s.first);
            i1.push_back (s.last);
            x0.push_back (s.t0);
            x1.push_back (s.t1);
        }
        out.add ("sung_first", i0);
        out.add ("sung_last", i1);
        out.add ("sung_t0", x0);
        out.add ("sung_t1", x1);
        i0.clear();
        i1.clear();
        x0.clear();
        for (const HeldSpan& h : heldSpans (L, notes, dbg.binding, ed))
        {
            i0.push_back (h.k0);
            i1.push_back (h.k1);
            i2.push_back (h.note);
            x0.push_back (h.strength);
        }
        out.add ("held_k0", i0);
        out.add ("held_k1", i1);
        out.add ("held_note", i2);
        out.add ("held_strength", x0);
        // speed_applies and start_percents of every note
        std::vector<uint8_t> applies;
        std::vector<double> fA (L.n), sd, sv;
        for (size_t k = 0; k < L.n; ++k)
            fA[k] = L.c[k] + dbg.shiftAuto[k];
        for (size_t i = 0; i < notes.size(); ++i)
        {
            applies.push_back (speedApplies (L, dbg.fields.sigmaP, dbg.fields.D, dbg.shiftAuto, notes, dbg.binding, ed,
                                             (int64_t) i, cc, sc) ? 1 : 0);
            const int64_t ei = dbg.binding.noteEdit[i];
            double dp = 0.0, vp = 0.0;
            startPercents (L, fA.data(), notes[i], ei >= 0 ? &ed.notes[(size_t) ei] : nullptr, cc, sc, dp, vp, &sung[i]);
            sd.push_back (dp);
            sv.push_back (vp);
        }
        out.addBool ("speed_applies", applies);
        out.add ("start_drift", sd);
        out.add ("start_vibrato", sv);
        // free room and attack range of the given notes (with the composition's own fields and binding)
        const std::vector<int64_t> rooms = getI64 (in, "room_notes");
        std::vector<double> room;
        std::vector<uint8_t> rok;
        RangeOut ar;
        for (int64_t ni : rooms)
        {
            FreeRoom fr;
            const bool ok = noteFreeRoom (L, dbg.fields.sigmaT, notes, dbg.binding, ed, ni, cc, fr);
            rok.push_back (ok ? 1 : 0);
            for (double v : { fr.onset, fr.end, fr.ownEarliest, fr.ownLatest, fr.releasedEarliest, fr.releasedLatest,
                              fr.frontEarliest, fr.frontLatest, fr.backEarliest, fr.backLatest })
                room.push_back (v);
            AttackRange r;
            const bool okR = attackRange (L, dbg.fields.sigmaT, notes, dbg.binding, ed, ni, cc, r);
            ar.push (okR, r);
        }
        out.addBool ("room_ok", rok);
        out.addF64 ("rooms", room.data(), { (int64_t) rooms.size(), 10 });
        ar.add (out);
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpEditProfile, "edit_profile", "<in.nzd> <out.nzd>: the stages of edit.apply_edits and the "
                                                      "editor's queries and commands timed one by one on the edit_compose "
                                                      "input (docs/edit.md 5)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    AutomaticLayers L;
    if (! readLayers (in, L))
        return kError;
    const std::vector<Note> notes = readNotes (in);
    TakeEdits edits;
    if (! readEdits (in, edits))
        return kError;
    const ComposeConfig cc;
    const SegConfig sc;
    const int64_t repeat = std::max<int64_t> (1, in.scalarI64 ("repeat", 3));
    const auto best = [&] (auto&& fn)
    {
        double b = std::numeric_limits<double>::infinity();
        for (int64_t r = 0; r < repeat; ++r)
        {
            Stopwatch sw;
            fn();
            b = std::min (b, sw.ms());
        }
        return b;
    };
    // the stages, each in a workspace that has seen it before (the knobs' fields where nothing overrides them)
    const TakeEdits ed = edits.canonical();
    const Binding b = bindEdits (notes, ed.notes, cc.bindMinRatio);
    ComposeWorkspace ws;
    EditResult res;
    std::string err;
    if (! applyEdits (L, notes, edits, res, &err, cc, sc, nullptr, &ws))
    {
        std::fprintf (stderr, "%s\n", err.c_str());
        return kError;
    }
    const detail::Fields f = detail::fieldsInto (L, notes, b, ed, cc, ws);
    std::vector<double> u, h, g;
    out.addScalar ("ms_canonical", best ([&] { edits.canonical(); }));
    out.addScalar ("ms_bind", best ([&] { bindEdits (notes, ed.notes, cc.bindMinRatio); }));
    out.addScalar ("ms_fields", best ([&] { detail::fieldsInto (L, notes, b, ed, cc, ws); }));
    out.addScalar ("ms_held_spans", best ([&] { heldSpans (L, notes, b, ed); }));
    out.addScalar ("ms_automatic_map", best ([&] { detail::automaticMapInto (L, f.T, {}, u, ws); }));
    out.addScalar ("ms_automatic_shift", best ([&] { detail::automaticShiftInto (L, f.P, f.D, h); }));
    TimingInfo ti;
    std::vector<double> phases (4, std::numeric_limits<double>::infinity());
    out.addScalar ("ms_compose_timing", best ([&]
    {
        detail::composeTimingInto (L, f.T, notes, b, ed, cc, ws, u, &ti, false, nullptr);
        for (size_t p = 0; p < 4; ++p)
            phases[p] = std::min (phases[p], ti.phaseMs[p]);
    }));
    out.add ("ms_timing_phases", phases);
    std::fill (phases.begin(), phases.end(), std::numeric_limits<double>::infinity());
    PitchInfo pi;
    out.addScalar ("ms_compose_pitch", best ([&]
    {
        detail::composePitchInto (L, f.P, f.D, notes, b, ed, cc, sc, h, nullptr, pi, false, ws, nullptr);
        for (size_t p = 0; p < 4; ++p)
            phases[p] = std::min (phases[p], pi.phaseMs[p]);
    }));
    out.add ("ms_pitch_phases", phases);
    out.addScalar ("ms_compose_pitch_cold", best ([&]
    {
        ComposeWorkspace fresh;
        std::vector<double> hFresh;
        detail::composePitchInto (L, f.P, f.D, notes, b, ed, cc, sc, hFresh, nullptr, pi, false, fresh, nullptr);
    }));
    out.addScalar ("ms_gain", best ([&] { gainCurve (L, notes, b, ed, cc, g); }));
    out.addScalar ("ms_apply_edits", best ([&] { applyEdits (L, notes, edits, res, nullptr, cc, sc, nullptr, &ws); }));
    out.addScalar ("ms_describe_pitch", best ([&]
    {
        detail::describePitch (L, f.P, f.D, res.shiftCents.data(), notes, b, ed, cc, sc);
    }));
    out.addScalar ("ms_macro", best ([&] { correctPitchCommand (ed, notes, L, readMacro (in)); }));
    // per note of room_notes: the drag's queries and the commands that need the plan (mean and worst over the notes)
    const std::vector<double> planU = res.identity ? automaticMap (L, std::vector<double> (L.n, L.params.timingAmount), {})
                                                   : res.outTime;
    const std::vector<double> planS = res.identity ? h : res.shiftCents;
    std::vector<double> ms[5];
    for (const int64_t i : getI64 (in, "room_notes"))
    {
        const auto n = (size_t) i;
        FreeRoom fr;
        AttackRange ar;
        ms[0].push_back (best ([&] { detail::noteFreeRoomInto (L, f.T, notes, b, ed, i, cc, ws, nullptr, fr); }));
        ms[1].push_back (best ([&] { detail::attackRangeInto (L, f.T, notes, b, ed, i, cc, ws, nullptr, ar); }));
        const double mid = 0.5 * (notes[n].t0 + notes[n].t1);
        ms[2].push_back (best ([&] { splitCommand (ed, notes, mid, planU, planS, L, 0.0025, sc); }));
        if (n + 1 < notes.size())
            ms[3].push_back (best ([&] { mergeCommand (ed, notes, i, planU, planS, L, sc); }));
        ms[4].push_back (best ([&] { timeHandleCommand (ed, notes, i, mid, kNaN, planU, L); }));
    }
    const char* names[5] = { "room", "attack_range", "split", "merge", "time_handle" };
    for (size_t q = 0; q < 5; ++q)
    {
        double sum = 0.0, worst = 0.0;
        for (double x : ms[q])
        {
            sum += x;
            worst = std::max (worst, x);
        }
        out.addScalar (std::string ("ms_") + names[q], ms[q].empty() ? kNaN : sum / (double) ms[q].size());
        out.addScalar (std::string ("ms_") + names[q] + "_max", worst);
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpEditEngine, "edit_engine", "<in.nzd> <out.nzd>: the engine's functions for the editor "
                                                    "(core/engine/EngineEdits.cpp) on the edit_compose input "
                                                    "(docs/edit.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    auto L = std::make_shared<AutomaticLayers>();
    if (! readLayers (in, *L))
        return kError;
    NoteList nl;
    nl.notes = readNotes (in);
    TakeEdits edits;
    if (! readEdits (in, edits))
        return kError;
    const auto failed = [] (const char* what, Status s)
    {
        std::fprintf (stderr, "edit_engine %s: %s\n", what, toString (s));
        return kError;
    };
    // the automatic plan, made again from the layers; then the edits on it
    Plan plan;
    plan.step = L->step;
    plan.outTime = getVec (in, "plan_out_time");
    plan.shiftCents = getVec (in, "plan_shift_cents");
    plan.rigid = L->rigid;
    plan.layers = L;
    Plan again = plan;
    if (const Status s = engine::automaticPlan (again, nullptr); s != Status::ok)
        return failed ("automaticPlan", s);
    out.addScalarInt ("automatic_same", sameD (again.outTime, plan.outTime) && sameD (again.shiftCents, plan.shiftCents));
    EditReport report;
    EditWorkspace ws;
    engine::prepareWorkspace (plan, nl, ws);                 // as correct () does
    if (const Status s = engine::compose (edits, nl, plan, &report, &ws, true, nullptr); s != Status::ok)
        return failed ("compose", s);
    out.add ("out_time", plan.outTime);
    out.add ("shift_cents", plan.shiftCents);
    std::vector<NoteState> st;
    Stopwatch sw;
    if (const Status s = describeNotes (plan, nl, edits, st); s != Status::ok)
        return failed ("describeNotes", s);
    out.addScalar ("ms_describe", sw.ms());
    std::vector<double> v;
    std::vector<int64_t> bits;
    for (const NoteState& s : st)
    {
        for (double x : { s.u0, s.u1, s.autoU0, s.autoU1, s.centre, s.autoCentre, s.driftStartPct, s.vibratoStartPct,
                          s.transitionIn, s.attackSpeed, s.formantCents, s.gainDb })
            v.push_back (x);
        for (int64_t x : { s.edit, (int64_t) s.pinned, (int64_t) s.transitionAvailable, (int64_t) s.muted,
                           (int64_t) s.macroPitch })
            bits.push_back (x);
    }
    out.addF64 ("st", v.data(), { (int64_t) st.size(), 12 });
    out.addI64 ("st_bits", bits.data(), { (int64_t) st.size(), 5 });
    v.clear();
    bits.clear();
    RangeOut ranges;
    double msRoom = 0.0, msAttack = 0.0;
    const std::vector<int64_t> rooms = getI64 (in, "room_notes");
    for (const int64_t i : rooms)
    {
        NoteRoom r;
        Stopwatch s1;
        if (const Status s = noteFreeRoom (plan, nl, edits, i, r); s != Status::ok)
            return failed ("noteFreeRoom", s);
        msRoom += s1.ms();
        for (double x : { r.onset, r.end, r.ownEarliest, r.ownLatest, r.releasedEarliest, r.releasedLatest,
                          r.onsetEarliest, r.onsetLatest, r.endEarliest, r.endLatest })
            v.push_back (x);
        for (RoomKind k : { r.earliestWhy, r.latestWhy, r.onsetEarliestWhy, r.onsetLatestWhy, r.endEarliestWhy,
                            r.endLatestWhy })
            bits.push_back ((int64_t) k);
        for (bool x : { r.hasPrevious, r.hasNext, r.previousPinned, r.nextPinned })
            bits.push_back (x ? 1 : 0);
        AttackRange ar;
        Stopwatch s2;
        if (const Status s = attackRange (plan, nl, edits, i, ar); s != Status::ok)
            return failed ("attackRange", s);
        msAttack += s2.ms();
        ranges.push (true, ar);
    }
    out.addF64 ("rm", v.data(), { (int64_t) rooms.size(), 10 });
    out.addI64 ("rm_bits", bits.data(), { (int64_t) rooms.size(), 10 });
    ranges.add (out);
    out.addScalar ("ms_room", rooms.empty() ? 0.0 : msRoom / (double) rooms.size());
    out.addScalar ("ms_attack", rooms.empty() ? 0.0 : msAttack / (double) rooms.size());
    TakeEdits made;
    if (const Status s = correctPitch (plan, nl, edits, readMacro (in), nullptr, nullptr, made); s != Status::ok)
        return failed ("correctPitch", s);
    out.addString ("macro_json", toJson (made));
    if (in.has ("handle_note"))
    {
        if (const Status s = addTimeHandle (plan, nl, edits, in.scalarI64 ("handle_note", 0),
                                            in.scalarF64 ("handle_t", 0.0), in.scalarF64 ("handle_u", kNaN), made);
            s != Status::ok)
            return failed ("addTimeHandle", s);
        out.addString ("handle_json", toJson (made));
    }
    out.addScalarInt ("workspace_bytes", (int64_t) ws.memoryBytes());
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpEditCodec, "edit_codec", "<in.nzd> <out.nzd>: TakeEdits encode / hash / JSON, XXH64, the "
                                                  "edits blob (docs/edit.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    // XXH64 vectors
    {
        const std::vector<uint8_t> data = getBytes (in, "xxh_data");
        const std::vector<int64_t> off = getI64 (in, "xxh_offsets"), len = getI64 (in, "xxh_lengths"),
                                   seed = getI64 (in, "xxh_seeds");
        std::vector<int64_t> h;
        for (size_t i = 0; i < off.size() && i < len.size() && i < seed.size(); ++i)
        {
            if (off[i] < 0 || len[i] < 0 || (size_t) (off[i] + len[i]) > data.size())
            {
                std::fprintf (stderr, "xxh: range outside the data\n");
                return kError;
            }
            h.push_back (asI64 (xxh64 (data.data() + off[i], (size_t) len[i], asU64 (seed[i]))));
        }
        out.add ("xxh", h);
    }
    TakeEdits e;
    if (! readEdits (in, e))
        return kError;
    const std::vector<uint8_t> enc = e.encode();
    out.add ("encoded", enc);
    out.addScalarInt ("hash", asI64 (e.hash()));
    out.addScalarInt ("empty", e.empty() ? 1 : 0);
    out.addString ("canonical_json", toJson (e));
    const TakeEdits ap = e.automaticPart();
    out.addString ("automatic_json", toJson (ap));
    out.addScalarInt ("automatic_hash", asI64 (ap.hash()));
    const double dt = in.scalarF64 ("dt", 0.0);
    out.addString ("shifted_json", toJson (e.shifted (dt)));
    out.addString ("stored_json", toJson (e.shifted (dt).canonical().shifted (-dt).canonical()));
    {
        const char* why = checkEdits (e);
        out.addString ("check_edits", why != nullptr ? why : "");
        const char* why1 = checkEdits (e, NoteProp::kP1All);
        out.addString ("check_edits_p1", why1 != nullptr ? why1 : "");
        out.addScalarInt ("blob_format", (int64_t) blobFormat (e));
    }
    // the archive blob: round trip and refusals
    StoredEdits s;
    s.edits = e;
    s.sourceRate = in.scalarF64 ("blob_rate", 48000.0);
    s.revision = asU64 (in.scalarI64 ("blob_revision", 7));
    const std::vector<uint8_t> blob = encodeBlob (s);
    out.add ("blob", blob);
    int64_t roundTrip = 0;
    {
        StoredEdits d;
        std::string why;
        if (! blob.empty() && decodeBlob (blob.data(), blob.size(), d, &why) == BlobStatus::ok)
            roundTrip = (encodeBlob (d) == blob && d.revision == s.revision && d.sourceRate == s.sourceRate
                         && d.edits.encode() == e.encode()) ? 1 : 0;   // the canonical edits (-0.0 written as 0.0)
    }
    out.addScalarInt ("blob_roundtrip", roundTrip);
    {
        StoredEdits d;
        out.addScalarInt ("blob_p1_status", blob.empty() ? -1
                          : (int64_t) decodeBlob (blob.data(), blob.size(), d, nullptr, 1, NoteProp::kP1All));
    }
    // a given blob (the Python's encode_blob): both readers' status, the edits read, and whether they re-encode to it
    if (const io::Array* bi = in.find ("blob_in"))
    {
        const std::vector<uint8_t> b = getBytes (in, "blob_in");
        (void) bi;
        StoredEdits d, d1;
        std::string why;
        const BlobStatus st = decodeBlob (b.data(), b.size(), d, &why);
        out.addScalarInt ("blob_in_status", (int64_t) st);
        out.addString ("blob_in_why", why);
        out.addScalarInt ("blob_in_p1_status", (int64_t) decodeBlob (b.data(), b.size(), d1, nullptr, 1, NoteProp::kP1All));
        if (st == BlobStatus::ok)
        {
            out.addString ("blob_in_json", toJson (d.edits));
            out.addScalarInt ("blob_in_reencoded", encodeBlob (d) == b ? 1 : 0);
            out.addScalar ("blob_in_rate", d.sourceRate);
            out.addScalarInt ("blob_in_revision", asI64 (d.revision));
        }
    }
    // fuzz: every truncation and every single bit flip refused, a trailing byte refused, mutations with a recomputed
    // checksum parsed without crashing (each status counted), a newer format reported as such
    const int64_t fuzzN = in.scalarI64 ("fuzz_n", 0);
    if (fuzzN > 0 && ! blob.empty())
    {
        int64_t truncOk = 0, truncRefused = 0, flipOk = 0, flipRefused = 0, mutOk = 0, mutCorrupt = 0, mutNewer = 0,
                mutOther = 0, trailingRefused = 0, newerReported = 0;
        StoredEdits d;
        for (size_t n = 0; n < blob.size(); ++n)
        {
            if (decodeBlob (blob.data(), n, d) == BlobStatus::ok)
                ++truncOk;
            else
                ++truncRefused;
        }
        std::vector<uint8_t> b = blob;
        for (size_t i = 0; i < b.size(); ++i)
            for (int bit = 0; bit < 8; ++bit)
            {
                b[i] ^= (uint8_t) (1u << bit);
                if (decodeBlob (b.data(), b.size(), d) == BlobStatus::ok)
                    ++flipOk;
                else
                    ++flipRefused;
                b[i] ^= (uint8_t) (1u << bit);
            }
        {
            std::vector<uint8_t> t = blob;
            t.push_back (0);
            if (decodeBlob (t.data(), t.size(), d) != BlobStatus::ok)
                ++trailingRefused;
        }
        {
            std::vector<uint8_t> t = blob;
            t[4] = (uint8_t) (kEditsBlobFormat + 1);     // a format above ours: a newer writer
            if (decodeBlob (t.data(), t.size(), d) == BlobStatus::newerFormat)
                ++newerReported;
        }
        std::mt19937_64 rng ((uint64_t) in.scalarI64 ("fuzz_seed", 1));
        for (int64_t m = 0; m < fuzzN; ++m)
        {
            std::vector<uint8_t> t = blob;
            const size_t nMut = 1 + (size_t) (rng() % 4);
            for (size_t q = 0; q < nMut && t.size() > 28; ++q)
            {
                const size_t pos = 28 + (size_t) (rng() % (t.size() - 28));
                switch (rng() % 4)
                {
                    case 0: t[pos] = (uint8_t) rng(); break;                                  // a random byte
                    case 1: t[pos] ^= (uint8_t) (1u << (rng() % 8)); break;                   // a bit flip
                    case 2: t.insert (t.begin() + (std::ptrdiff_t) pos, (uint8_t) rng()); break;   // an inserted byte
                    default: t.erase (t.begin() + (std::ptrdiff_t) pos); break;              // a removed byte
                }
            }
            // recompute the payload size and the checksum so the structure checks are reached
            const uint64_t payload = (uint64_t) (t.size() - 28);
            for (int i = 0; i < 8; ++i)
                t[12 + (size_t) i] = (uint8_t) (payload >> (8 * i));
            const uint64_t sum = blobChecksum (t.data(), t.size());
            for (int i = 0; i < 8; ++i)
                t[20 + (size_t) i] = (uint8_t) (sum >> (8 * i));
            switch (decodeBlob (t.data(), t.size(), d))
            {
                case BlobStatus::ok: ++mutOk; break;
                case BlobStatus::corrupt: ++mutCorrupt; break;
                case BlobStatus::newerFormat: ++mutNewer; break;
                default: ++mutOther; break;
            }
        }
        out.addScalarInt ("fuzz_trunc_ok", truncOk);
        out.addScalarInt ("fuzz_trunc_refused", truncRefused);
        out.addScalarInt ("fuzz_flip_ok", flipOk);
        out.addScalarInt ("fuzz_flip_refused", flipRefused);
        out.addScalarInt ("fuzz_trailing_refused", trailingRefused);
        out.addScalarInt ("fuzz_newer_reported", newerReported);
        out.addScalarInt ("fuzz_mut_ok", mutOk);
        out.addScalarInt ("fuzz_mut_corrupt", mutCorrupt);
        out.addScalarInt ("fuzz_mut_newer", mutNewer);
        out.addScalarInt ("fuzz_mut_other", mutOther);
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpEditCommand, "edit_command", "<in.nzd> <out.nzd>: the editor's commands (edit.split_command and "
                                                      "the rest; docs/edit.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    TakeEdits e;
    if (! readEdits (in, e))
        return kError;
    const std::vector<Note> notes = readNotes (in);
    const std::string cmd = in.getString ("command");
    SegConfig sc;
    ComposeConfig cc;
    if (! readOverrides (in, "seg_", sc) || ! readOverrides (in, "cmp_", cc))
        return kError;
    AutomaticLayers L;
    if (in.has ("lay_g_full") && ! readLayers (in, L))
        return kError;
    const std::vector<double> fo = getVec (in, "final_out_time"), fs = getVec (in, "final_shift");
    const int64_t i = in.scalarI64 ("i", 0);
    const int64_t repeat = std::max<int64_t> (1, in.scalarI64 ("repeat", 1));
    std::function<TakeEdits()> run;
    std::vector<NotePins> changes;
    std::vector<int64_t> sel;
    std::vector<GhostNote> ghosts;
    std::vector<double> ot;
    PitchMacro m;
    if (cmd == "split")
    {
        run = [&] { return splitCommand (e, notes, in.scalarF64 ("t", 0.0), fo, fs, L, in.scalarF64 ("f0_hop", 0.0025), sc); };
    }
    else if (cmd == "merge")
    {
        if (fo.empty())
            run = [&] { return mergeCommand (e, notes, i); };
        else
            run = [&] { return mergeCommand (e, notes, i, fo, fs, L, sc); };
    }
    else if (cmd == "reset")
    {
        run = [&] { return resetNote (e, notes, i, (uint32_t) in.scalarI64 ("bits", NoteProp::kAll)); };
    }
    else if (cmd == "edit_notes")
    {
        const std::vector<int64_t> en = getI64 (in, "en_note"), bits = getI64 (in, "en_bits"), clear = getI64 (in, "en_clear");
        for (size_t q = 0; q < en.size() && q < bits.size() && q < clear.size(); ++q)
        {
            NotePins p;
            p.note = en[q];
            p.setBits = (uint32_t) bits[q];
            p.clearFlags = (uint32_t) clear[q];
            changes.push_back (p);
        }
        for (const ValueField& f : kValueFields)
        {
            const std::vector<double> x = getVec (in, std::string ("en_") + f.name);
            for (size_t q = 0; q < changes.size() && q < x.size(); ++q)
                *changes[q].values.field (f.bit) = x[q];
        }
        // one note: through editNoteCommand, as the editor's single edits go
        if (changes.size() == 1)
            run = [&]
            {
                const NotePins& p = changes[0];
                return editNoteCommand (e, notes, p.note, p.setBits, p.values, p.clearFlags, fo.empty() ? nullptr : &fo);
            };
        else
            run = [&] { return editNotesCommand (e, notes, changes, fo.empty() ? nullptr : &fo); };
    }
    else if (cmd == "transition")
    {
        run = [&] { return transitionCommand (e, notes, i, in.scalarF64 ("kappa", 1.0)); };
    }
    else if (cmd == "time_handle")
    {
        run = [&] { return timeHandleCommand (e, notes, i, in.scalarF64 ("t_in", 0.0), in.scalarF64 ("u_out", kNaN), fo, L); };
    }
    else if (cmd == "correct_pitch")
    {
        m = readMacro (in);
        sel = getI64 (in, "selection");
        ghosts = readGhosts (in);
        ot = getVec (in, "out_time");
        run = [&]
        {
            return correctPitchCommand (e, notes, L, m, in.scalarI64 ("selection_all", 1) != 0 ? nullptr : &sel,
                                        in.find ("ghost_u0") ? &ghosts : nullptr, ot.size() == L.n ? &ot : nullptr, cc, sc);
        };
    }
    else
    {
        std::fprintf (stderr, "edit_command: unknown command '%s'\n", cmd.c_str());
        return kUsage;
    }
    TakeEdits r;
    double best = std::numeric_limits<double>::infinity();
    for (int64_t q = 0; q < repeat; ++q)
    {
        Stopwatch sw;
        r = run();
        best = std::min (best, sw.ms());
    }
    out.addScalar ("ms", best);
    out.addString ("json", toJson (r));
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpEditKeys, "edit_keys", "<in.nzd> <out.nzd>: scales, scale snap, key suggestion, note "
                                                "stability (P2 F5, docs/edit.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    // the scale table
    {
        std::string names;
        std::vector<int64_t> counts, degrees;
        for (size_t i = 0; i < scaleCount(); ++i)
        {
            const ScaleInfo& sc = scaleAt (i);
            names += (i ? "," : "");
            names += sc.name;
            counts.push_back (sc.count);
            for (int j = 0; j < sc.count; ++j)
                degrees.push_back (sc.degrees[j]);
        }
        out.addString ("scale_names", names);
        out.add ("scale_counts", counts);
        out.add ("scale_degrees", degrees);
        std::vector<double> prof;
        for (KeyProfile p : { KeyProfile::krumhansl, KeyProfile::temperley })
            for (const auto& row : keyProfile (p))
                prof.insert (prof.end(), row.begin(), row.end());
        out.add ("key_profiles", prof);
    }
    // masks: tonic x scale index, and custom sets (offsets into a flat list)
    {
        const std::vector<int64_t> tn = getI64 (in, "mask_tonic"), si = getI64 (in, "mask_scale");
        std::vector<int64_t> m;
        for (size_t i = 0; i < tn.size() && i < si.size(); ++i)
            m.push_back (scaleMask ((int) tn[i], scaleAt ((size_t) si[i])));
        out.add ("mask_out", m);
        const std::vector<int64_t> ct = getI64 (in, "custom_tonic"), co = getI64 (in, "custom_offsets"),
                                   cl = getI64 (in, "custom_lengths"), cv = getI64 (in, "custom_values");
        std::vector<int64_t> cm;
        for (size_t i = 0; i < ct.size() && i < co.size() && i < cl.size(); ++i)
        {
            std::vector<int> rel;
            for (int64_t j = 0; j < cl[i]; ++j)
                rel.push_back ((int) cv[(size_t) (co[i] + j)]);
            cm.push_back (scaleMask ((int) ct[i], rel.data(), rel.size()));
        }
        out.add ("custom_out", cm);
    }
    // scale snap and the snap modes
    {
        const std::vector<double> c = getVec (in, "snap_cents"), tu = getVec (in, "snap_tuning");
        const std::vector<int64_t> m = getI64 (in, "snap_mask");
        std::vector<double> o;
        for (size_t i = 0; i < c.size() && i < m.size() && i < tu.size(); ++i)
            o.push_back (scaleSnap (c[i], (uint32_t) m[i], tu[i]));
        out.add ("snap_out", o);
        const std::vector<double> sc = getVec (in, "snapc_cents"), st = getVec (in, "snapc_tuning"),
                                  sg = getVec (in, "snapc_ghost"), ss = getVec (in, "snapc_start");
        const std::vector<int64_t> sm = getI64 (in, "snapc_mode"), sk = getI64 (in, "snapc_mask");
        std::vector<double> so;
        for (size_t i = 0; i < sc.size() && i < sm.size() && i < sk.size() && i < st.size() && i < sg.size()
                           && i < ss.size(); ++i)
            so.push_back (snapCentre (sc[i], (SnapMode) sm[i], (uint32_t) sk[i], st[i], sg[i], ss[i]));
        out.add ("snapc_out", so);
    }
    // key suggestion per set (flat centres / weights with offsets and lengths)
    {
        const std::vector<double> c = getVec (in, "key_centres"), w = getVec (in, "key_weights"),
                                  tu = getVec (in, "key_tuning");
        const std::vector<int64_t> off = getI64 (in, "key_offsets"), len = getI64 (in, "key_lengths"),
                                   pr = getI64 (in, "key_profile");
        std::vector<int64_t> valid, tonic, mode, mask, rt, rm;
        std::vector<double> tun, score, est, rs, pcp, topS;
        std::vector<int64_t> topT, topM;
        for (size_t i = 0; i < off.size() && i < len.size(); ++i)
        {
            const double* cc = c.data() + off[i];
            const double* ww = w.data() + off[i];
            const size_t n = (size_t) len[i];
            est.push_back (estimateTuning (cc, ww, n));
            KeySuggestion k;
            const KeyProfile p = (i < pr.size() && pr[i] == 0) ? KeyProfile::krumhansl : KeyProfile::temperley;
            const bool ok = suggestKey (cc, ww, n, k, p, i < tu.size() ? tu[i] : kNaN);
            valid.push_back (ok ? 1 : 0);
            tonic.push_back (ok ? k.tonic : -1);
            mode.push_back (ok ? k.mode : -1);
            mask.push_back (ok ? (int64_t) k.mask : 0);
            tun.push_back (ok ? k.tuningCents : kNaN);
            score.push_back (ok ? k.score : kNaN);
            for (size_t j = 0; j < 24; ++j)
            {
                rs.push_back (ok ? k.ranking[j].score : kNaN);
                rt.push_back (ok ? k.ranking[j].tonic : -1);
                rm.push_back (ok ? k.ranking[j].mode : -1);
            }
            for (size_t j = 0; j < 3; ++j)
            {
                topS.push_back (ok ? k.top[j].score : kNaN);
                topT.push_back (ok ? k.top[j].tonic : -1);
                topM.push_back (ok ? k.top[j].mode : -1);
            }
            for (size_t j = 0; j < 12; ++j)
                pcp.push_back (ok ? k.pcp[j] : kNaN);
        }
        out.add ("key_valid", valid);
        out.add ("key_tonic", tonic);
        out.add ("key_mode", mode);
        out.add ("key_mask", mask);
        out.add ("key_tuning_out", tun);
        out.add ("key_score", score);
        out.add ("key_est_tuning", est);
        out.add ("key_rank_score", rs);
        out.add ("key_rank_tonic", rt);
        out.add ("key_rank_mode", rm);
        out.add ("key_top_score", topS);
        out.add ("key_top_tonic", topT);
        out.add ("key_top_mode", topM);
        out.add ("key_pcp", pcp);
    }
    // note stability of a take (the segmentation input + notes) and the ghost key of given ghosts
    if (in.find ("f0_cents") != nullptr)
    {
        SegInput si;
        SegStore st;
        if (! readSegInput (in, "", si, st))
            return kError;
        SegConfig scfg;
        if (! readOverrides (in, "seg_", scfg))
            return kError;
        const std::vector<Note> notes = readNotes (in);
        out.add ("stability", noteStability (si, readSpans (in, "oct_"), notes, scfg, in.scalarF64 ("stab_c", kStabilityC)));
    }
    if (in.find ("ghost_u0") != nullptr)
    {
        const std::vector<GhostNote> g = readGhosts (in);
        const std::vector<double> stv = getVec (in, "ghost_stability");
        KeySuggestion k;
        const bool ok = ghostKey (g, stv.size() == g.size() ? &stv : nullptr, k);
        out.addScalarInt ("gk_valid", ok ? 1 : 0);
        out.addScalarInt ("gk_tonic", ok ? k.tonic : -1);
        out.addScalarInt ("gk_mode", ok ? k.mode : -1);
        out.addScalar ("gk_tuning", ok ? k.tuningCents : kNaN);
        out.addScalar ("gk_score", ok ? k.score : kNaN);
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpEditNoRef, "edit_noref", "<in.nzd> <out.nzd>: edit.reference_free_plan (docs/edit.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    SegInput si;
    SegStore st;
    if (! readSegInput (in, "", si, st))
        return kError;
    planner::PlanConfig cfg;
    if (! readOverrides (in, "cfg_", cfg))
        return kError;
    std::vector<double> ot, sh;
    std::vector<uint8_t> rg;
    AutomaticLayers L;
    std::string err;
    if (! referenceFreePlan (si, readSpans (in, "oct_"), readParams (in), cfg, ot, sh, rg, L, &err))
    {
        std::fprintf (stderr, "%s\n", err.c_str());
        return kError;
    }
    out.add ("out_time", ot);
    out.add ("shift_cents", sh);
    out.addBool ("plan_rigid", rg);
    addLayers (out, L);
    return saveOutput (a.positional[1], out) ? kOk : kError;
}
