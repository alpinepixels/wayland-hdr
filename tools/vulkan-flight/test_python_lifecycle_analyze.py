import tempfile
import unittest
from pathlib import Path
from python_lifecycle_analyze import analyze, HEADER, RECORD

class LifecycleAnalyzerTest(unittest.TestCase):
    def trace(self, flags=34, overflow=0):
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)
            def rec(seq,e,domain=0,a=0,b=0,size=0,aux=0):
                return RECORD.pack(seq,seq*1000,e,1,0,2,5,domain,a,b,size,aux,1,b'')
            rows=[rec(1,10),rec(2,11),rec(3,72,10,123,7,10,40),rec(4,73,0,123,7,1,2),rec(5,74,0,123,7,0,0),rec(6,12),rec(7,13)]
            (p/'trace').write_bytes(HEADER.pack(b'KPYFL001',1,128,len(rows),len(rows)+overflow,1,flags,0)+b''.join(rows))
            return analyze(p/'trace',p/'out')
    def test_counts_without_double_counting_slow_wait(self):
        s=self.trace(); self.assertTrue(s['complete_capture'])
        g=s['gil_detail_totals']; self.assertEqual(g['acquisitions'],10); self.assertEqual(g['releases'],10); self.assertEqual(g['wait_ns'],40); self.assertEqual(g['sampled_cpu_ns'],2)
    def test_overflow_invalidates(self):
        self.assertFalse(self.trace(overflow=1)['complete_capture'])
    def test_deep_mode_rejected(self):
        with self.assertRaises(ValueError): self.trace(flags=31)
    def test_missing_audit_invalidates(self):
        self.assertFalse(self.trace(flags=32)['complete_capture'])

if __name__=='__main__': unittest.main()
