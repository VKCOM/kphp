from . import JobWorkersApiTestCase


class TestErrors(JobWorkersApiTestCase):
    def test_nothing_replied(self):
        """verify that a job finishing without a response returns the nothing replied error"""
        response = self.web_server.http_get(uri="/test_nothing_replied")
        self.assertEqual(response.status_code, 200)
        result = response.json()
        self.assertEqual(result["error_code"], -2001)
        self.assertEqual(result["error"].lower(), "nothing replied")

    def test_job_timeout(self):
        """verify that a job exceeding its timeout returns the timeout error"""
        response = self.web_server.http_get(uri="/test_job_timeout")
        self.assertEqual(response.status_code, 200)
        result = response.json()
        self.assertEqual(result["error_code"], -102)
        self.assertTrue(result["error"])
        expected_log = "job worker timeout" if self.should_use_k2() else "Critical error during script execution: timeout"
        self.web_server.assert_log([expected_log], timeout=10)

    def test_job_exception(self):
        """verify that an unhandled exception is returned with the exception error code and message"""
        response = self.web_server.http_get(uri="/test_job_exception")
        self.assertEqual(response.status_code, 200)
        result = response.json()
        self.assertEqual(result["error_code"], -103)
        self.assertIn("test job exception", result["error"])
        if not self.should_use_k2():
            self.web_server.assert_log(2 * ["Error 0: test job exception"], timeout=10)

    def test_store_response_outside_job(self):
        """verify that storing a response outside a job returns the incorrect call error"""
        response = self.web_server.http_get(uri="/test_store_response_outside_job")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), -3000)
        if not self.should_use_k2():
            self.web_server.assert_log(["this is a not job request"], timeout=10)

    def test_store_response_twice(self):
        """verify that the first response is delivered and the second attempt returns the send error"""
        response = self.web_server.http_get(uri="/test_store_response_twice")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {
            "values": [4, 9],
            "label": "FIRST RESPONSE",
            "sum": 5,
        })
        expected_logs = ["duplicate store_response result: -3003"]
        if not self.should_use_k2():
            expected_logs.append("The reply has been already sent")
        self.web_server.assert_log(expected_logs, timeout=10)

    def test_store_response_no_reply(self):
        """verify that attempting to store a response in a no-reply job returns the send error"""
        response = self.web_server.http_get(uri="/test_store_response_no_reply")
        self.assertEqual(response.status_code, 200)
        self.assertIs(response.json(), True)
        expected_logs = ["no-reply store_response result: -3003"]
        if not self.should_use_k2():
            expected_logs.append("Job has no-reply flag")
        self.web_server.assert_log(expected_logs, timeout=10)

    def test_invalid_mixed_response(self):
        """verify that a response containing a mixed object is rejected and a valid response can still be sent"""
        response = self.web_server.http_get(uri="/test_invalid_mixed_response")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), -3000 if self.should_use_k2() else -3002)
        if not self.should_use_k2():
            self.web_server.assert_log([
                "objects inside mixed are not supported",
                "too big response",
            ], timeout=10)
