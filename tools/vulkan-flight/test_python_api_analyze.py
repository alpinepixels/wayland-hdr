import tempfile
import unittest
from pathlib import Path

from python_api_analyze import api_id, dictionary, report
from python_lifecycle_analyze import HEADER, RECORD, analyze


class ApiAnalyzerTest(unittest.TestCase):
    def fixture(self, *, omit_cpu=False, unknown=False):
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)
            name='xbmc._wrap_test'
            ident=api_id(name)
            api=ident+1 if unknown else ident
            def rec(seq,e,domain=0,a=0,b=0,size=0,aux=0):
                return RECORD.pack(seq,seq*1000,e,1,0,2,5,domain,a,b,size,aux,1,b'')
            entries=[(10,), (11,), (72,2,123,7,2,40),
                     (75,0,api,100,3,200)]
            if not omit_cpu:
                entries.append((76,2,api,100,1,50))
            entries.extend([(77,0,api,1,1,10),(12,),(13,)])
            data=[rec(i+1,*e) for i,e in enumerate(entries)]
            trace=p/'trace'
            trace.write_bytes(HEADER.pack(b'KPYFL001',1,128,len(data),len(data),1,98,0)+b''.join(data))
            life=analyze(trace,p/'out')
            self.assertTrue(life['complete_capture'])
            return report(trace,p/'out',{ident:name},life)

    def test_reconcile(self):
        s=self.fixture()
        self.assertTrue(s['complete_api_capture'])
        self.assertEqual(s['wrapper_calls'],3)
        self.assertEqual(s['attributed_gil_acquisitions'],1)
        self.assertEqual(s['unattributed_gil_acquisitions'],1)
        self.assertEqual(s['ranked'][0]['python_error_observations'],1)
        self.assertEqual(s['ranked'][0]['estimated_inclusive_cpu_ns'],150)

    def test_missing_record(self):
        self.assertFalse(self.fixture(omit_cpu=True)['complete_api_capture'])

    def test_unknown_identity(self):
        self.assertFalse(self.fixture(unknown=True)['complete_api_capture'])

    def test_dictionary_coverage(self):
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'AddonModuleXbmc.i.cpp'
            p.write_text('SWIGINTERN int _wrap_test(PyObject *self) {\n ApiId("xbmc._wrap_test");\n}\n')
            ids, inv=dictionary(p.parent)
            self.assertEqual(ids,{api_id('xbmc._wrap_test'):'xbmc._wrap_test'})
            p.write_text('SWIGINTERN int _wrap_test(PyObject *self) {\n}\n')
            with self.assertRaises(ValueError):
                dictionary(p.parent)


if __name__=='__main__':
    unittest.main()
