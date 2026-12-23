"""Unit tests for tools/v2m_eval.py: MIDI parser, fidelity metrics and gate."""
import copy
import math
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import v2m_eval as ev  # noqa: E402


def smf(events, tempo=500000, ppq=960):
    """events: [(delta_ticks, bytes)]."""
    def vlq(x):
        out = [x & 0x7F]
        x >>= 7
        while x:
            out.insert(0, (x & 0x7F) | 0x80)
            x >>= 7
        return bytes(out)

    trk = vlq(0) + b"\xff\x51\x03" + tempo.to_bytes(3, "big")
    for delta, msg in events:
        trk += vlq(delta) + bytes(msg)
    trk += b"\x00\xff\x2f\x00"
    return b"MThd" + struct.pack(">IHHH", 6, 0, 1, ppq) + b"MTrk" + struct.pack(">I", len(trk)) + trk


def bend(ch, semis, rng):
    v = 8192 + int(round(semis / rng * 8192))
    return (0xE0 | ch, v & 0x7F, v >> 7)


def rpn_range(ch, semis):
    return [(0, (0xB0 | ch, 101, 0)), (0, (0xB0 | ch, 100, 0)), (0, (0xB0 | ch, 6, semis))]


class ParserTest(unittest.TestCase):
    def test_times_follow_tempo_and_running_status(self):
        ev_ = ev.parse_midi(smf([(1920, (0x90, 60, 100)), (960, (60, 0))]))
        self.assertEqual([(e[1], e[2], e[3]) for e in ev_], [(0x90, 60, 100), (0x90, 60, 0)])
        self.assertAlmostEqual(ev_[0][0], 1.0)
        self.assertAlmostEqual(ev_[1][0], 1.5)
        slow = ev.parse_midi(smf([(960, (0x90, 60, 100))], tempo=1000000))
        self.assertAlmostEqual(slow[0][0], 1.0)

    def test_rejects_other_files(self):
        with self.assertRaises(ValueError):
            ev.parse_midi(b"RIFF0000WAVE")

    def test_bend_uses_rpn_range_per_channel(self):
        events = ev.parse_midi(smf(rpn_range(1, 48) + [
            (0, bend(1, 0.5, 48)), (0, (0x91, 60, 90)), (0, (0xD1, 70)), (1920, (0x81, 60, 0)),
            (0, bend(2, 1.0, 2)), (0, (0x92, 62, 90))]))
        a, b = ev.sample_midi(events, [0.5, 1.5])
        self.assertAlmostEqual(a[0], 60.5, places=2)
        self.assertEqual(a[1], 70)
        self.assertAlmostEqual(b[0], 63.0, places=2)  # default range 2
        self.assertIsNone(b[1])


class FidelityTest(unittest.TestCase):
    def test_cents_and_coverage(self):
        events = ev.parse_midi(smf([(0, (0x90, 69, 90)), (1920, (0x80, 69, 0))]))
        sharp = 440.0 * 2 ** (30 / 1200)
        r = ev.pitch_fidelity([(0.1, sharp), (0.5, 440.0), (0.7, 0.0), (2.0, 440.0)], events)
        self.assertEqual((r["voiced"], r["covered"]), (3, 2))
        self.assertAlmostEqual(r["cents"][0], 30.0, places=3)
        self.assertAlmostEqual(r["cents"][1], 0.0, places=3)
        a = ev.aggregate_fidelity([r])
        self.assertAlmostEqual(a["cents_median"], 15.0)
        self.assertAlmostEqual(a["coverage"], 0.6667)

    def test_silent_output_has_no_coverage(self):
        r = ev.pitch_fidelity([(0.1, 440.0)], [])
        a = ev.aggregate_fidelity([r])
        self.assertEqual((a["coverage"], a["cents_median"]), (0.0, None))

    def test_dynamics_follow_the_envelope(self):
        env = [-40.0 + i * 0.1 for i in range(100)]
        up = [(0.0, 0x90, 60, 90)] + [(i * ev.ENV_HOP, 0xD0, i, 0) for i in range(100)]
        flat = [(0.0, 0x90, 60, 90), (0.0, 0xD0, 64, 0)]
        self.assertGreater(ev.dynamics_fidelity(env, up)["dyn_corr"], 0.99)
        self.assertEqual(ev.dynamics_fidelity(env, flat)["dyn_corr"], 0.0)

    def test_envelope_reads_16_bit_pcm(self):
        pcm = struct.pack("<800h", *([16384, -16384] * 400))
        fmt = struct.pack("<HHIIHH", 1, 1, 8000, 16000, 2, 16)
        with tempfile.TemporaryDirectory() as td:
            path = os.path.join(td, "a.wav")
            ev.write_riff(path, fmt, pcm)
            env = ev.loudness_envelope(path)
        self.assertEqual(len(env), 10)
        self.assertAlmostEqual(env[5], 20 * math.log10(0.5), places=3)

    def test_tuning_offset_wraps(self):
        self.assertAlmostEqual(ev.tuning_offset([[0, 1, 60.3], [1, 2, 62.3]]), 30.0, places=3)
        self.assertAlmostEqual(abs(ev.tuning_offset([[0, 1, 60.45], [1, 2, 61.55]])), 50.0, delta=5.1)


class ArgsTest(unittest.TestCase):
    def test_switch_has_no_value(self):
        self.assertEqual(ev.engine_args({"live": "1", "auto-tune": "0"}), ["--live", "--auto-tune", "0"])
        self.assertEqual(ev.engine_args({"live": "0"}), [])


class GateTest(unittest.TestCase):
    BASE = dict(kind="run", split="all", rows=[{"id": "a"}], summary=dict(sets=dict(v=dict(
        notes=dict(f_onset_pitch=0.5),
        fidelity=dict(cents_median=6.0, cents_p90=27.0, coverage=0.96, dyn_corr=0.8)))))

    def changed(self, key, value):
        doc = copy.deepcopy(self.BASE)
        doc["summary"]["sets"]["v"]["fidelity"][key] = value
        return doc

    def test_same_run_passes(self):
        self.assertEqual(ev.gate_check(self.BASE, self.BASE)[1], [])

    def test_direction_and_tolerance(self):
        for key, ok, bad in (("cents_median", 6.9, 7.5), ("coverage", 0.955, 0.9), ("dyn_corr", 0.9, 0.7)):
            self.assertEqual(ev.gate_check(self.BASE, self.changed(key, ok))[1], [], key)
            self.assertEqual(len(ev.gate_check(self.BASE, self.changed(key, bad))[1]), 1, key)
        self.assertEqual(len(ev.gate_check(self.BASE, self.changed("cents_median", None))[1]), 1)

    def test_not_comparable(self):
        for change in (dict(split="tune"), dict(rows=[]), dict(kind="sweep")):
            with self.assertRaises(ValueError):
                ev.gate_check(self.BASE, dict(self.BASE, **change))


if __name__ == "__main__":
    unittest.main()
