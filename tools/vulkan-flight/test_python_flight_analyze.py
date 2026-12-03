import struct
import tempfile
import unittest
from pathlib import Path
from python_flight_analyze import analyse, HEADER, RECORD, MASK

def record(seq,event,domain=0,a=0,b=0,size=0,aux=0,owner=1):
    encode=lambda p: p ^ MASK if p else 0
    return RECORD.pack(seq, seq*100, event, owner,0,0,5,domain,
                       encode(a),encode(b),size,aux,1,b"test")

class PythonFlightTests(unittest.TestCase):
    def run_trace(self, events, capacity=None, attempted=None):
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)
            n=len(events)
            (p/"trace").write_bytes(HEADER.pack(b"KPYFL001",1,128,
                    capacity or n,attempted or n,999,31,0)+b"".join(events))
            (p/"lsan").write_text(
                "Direct leak of 40 byte(s) in 2 object(s) allocated from:\n"
                "0x1000 (20 bytes)\n0x2000 (20 bytes)\n"
                "SUMMARY: AddressSanitizer: 40 byte(s) leaked in 2 allocation(s)\n")
            return analyse(p/"trace",[p/"lsan"],p/"out")

    def test_failed_realloc_restores_previous_and_moved_realloc_retires_old(self):
        events=[record(1,10),record(2,11),record(3,1,1,0x1000,size=20),
                record(4,4,1,0x1000,size=50),
                record(5,5,1,0x1000,0,size=50,aux=4),
                record(6,1,1,0x3000,size=10),
                record(7,4,1,0x3000,size=20),
                record(8,5,1,0x3000,0x2000,size=20,aux=7),
                record(9,12),record(10,13)]
        result=self.run_trace(events)
        self.assertTrue(result["complete_replay"])
        self.assertEqual(result["lsan_matches"]["exact_address_bytes"],40)
        self.assertEqual(sum(x["count"] for x in result["domain_retained"]),2)

    def test_domain_overlap_not_double_counted(self):
        result=self.run_trace([record(1,1,1,0x1000,size=20),
                               record(2,1,3,0x1000,size=20),record(3,13)])
        self.assertEqual(result["lsan_matches"]["ambiguous_domains_bytes"],20)
        self.assertEqual(result["lsan_matches"]["no_exact_address_bytes"],20)

    def test_overflow_invalidates_complete_replay(self):
        result=self.run_trace([record(1,13)],capacity=1,attempted=2)
        self.assertFalse(result["complete_replay"])
        self.assertEqual(result["replay_diagnostics"]["overflow"],1)

    def test_collision_invalidates_complete_replay(self):
        result=self.run_trace([record(1,1,1,0x1000,size=20),
                               record(2,1,1,0x1000,size=20),record(3,13)])
        self.assertFalse(result["complete_replay"])

if __name__ == "__main__":
    unittest.main()
