from . import JobWorkersApiTestCase


class TestInvalidArguments(JobWorkersApiTestCase):
    def test_nan_timeout(self):
        """verify that all job start functions reject NaN timeouts"""
        if not self.should_use_k2():
            self.skipTest("legacy job workers do not validate NaN timeouts")
        response = self.web_server.http_get(uri="/test_nan_timeout")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"start": False, "start_no_reply": False, "start_multi_count": 0})
        self.web_server.assert_log(3 * ["timeout is NaN"], timeout=10)

    def test_null_request(self):
        """verify that both single job start functions reject a null request"""
        response = self.web_server.http_get(uri="/test_null_request")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"start": False, "start_no_reply": False})
        if not self.should_use_k2():
            self.web_server.assert_log(2 * ["the request shouldn't be null"], timeout=10)

    def test_invalid_mixed_request(self):
        """verify that both single job start functions reject a request containing an unsupported mixed object"""
        response = self.web_server.http_get(uri="/test_invalid_mixed_request")
        self.assertEqual(response.status_code, 200)
        result = response.json()
        self.assertIs(result["start"], False)
        self.assertIs(result["start_no_reply"], False)
        if not self.should_use_k2():
            self.web_server.assert_log(2 * [
                "objects inside mixed are not supported",
                "too big request",
            ], timeout=10)

    def test_fetch_request_outside_job(self):
        """verify that fetching a job request outside a job instance returns null"""
        response = self.web_server.http_get(uri="/test_fetch_request_outside_job")
        self.assertEqual(response.status_code, 200)
        self.assertIsNone(response.json())
        if not self.should_use_k2():
            self.web_server.assert_log(["there is no job request"], timeout=10)

    def test_start_multi_invalid_arguments(self):
        """verify that empty batches and batches containing null requests return no job ids"""
        response = self.web_server.http_get(uri="/test_start_multi_invalid_arguments")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"empty": [], "null_request": []})
        if not self.should_use_k2():
            self.web_server.assert_log(["Can't send multiple jobs:.* is null"], timeout=10)

    def test_null_response(self):
        """verify that a null response is rejected and a subsequent valid response is accepted"""
        response = self.web_server.http_get(uri="/test_null_response")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), -3000)
        if not self.should_use_k2():
            self.web_server.assert_log(["the response shouldn't be null"], timeout=10)
