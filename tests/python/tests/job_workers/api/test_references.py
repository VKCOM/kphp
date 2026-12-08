from multiprocessing.dummy import Pool as ThreadPool

from . import JobWorkersApiTestCase


class TestReferences(JobWorkersApiTestCase):
    def test_copy_exceptions(self):
        """verify that deep copies preserve builtin and user-defined exception types, fields and traces"""
        response = self.web_server.http_get(uri="/test_copy_exceptions")
        self.assertEqual(response.status_code, 200)
        self.assertIs(response.json(), True)

    def test_copy_exception_trace_to_cache(self):
        """verify that a job worker can store a copied exception trace in instance cache"""
        response = self.web_server.http_get(uri="/test_copy_exception_trace_to_cache")
        self.assertEqual(response.status_code, 200)
        self.assertIs(response.json(), True)

    def check_reference_invariant(self, _):
        response = self.web_server.http_get(uri="/test_reference_invariant")
        self.assertEqual(response.status_code, 200)
        self.assertIs(response.json(), True)

    def test_reference_invariant(self):
        """verify that deep copies preserve polymorphic references, cycles and refcounts across many jobs"""
        with ThreadPool(5) as pool:
            for _ in pool.imap_unordered(self.check_reference_invariant, range(1000)):
                pass
