from . import JobWorkersApiTestCase


class TestTimeoutLifecycle(JobWorkersApiTestCase):
    def assert_job_timed_out(self, label):
        expected_logs = [f"{label} started"]
        if self.should_use_k2():
            expected_logs.extend(["job worker timeout", r"set_exit_code\(exit_code=1\)"])
        else:
            expected_logs.append("Critical error during script execution: timeout")
        self.web_server.assert_log(expected_logs, timeout=10)
        self.assertFalse(any(f"{label} finished" in line for line in self.web_server.get_log()))

    def test_timeout_after_response(self):
        """verify that sending a response does not cancel the job execution timeout"""
        response = self.web_server.http_get(uri="/test_timeout_after_response")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {
            "values": [4, 9],
            "label": "TIMEOUT RESPONSE",
            "sum": 5,
        })
        self.assert_job_timed_out("timeout after response")

    def test_no_reply_timeout(self):
        """verify that no-reply jobs are interrupted when their timeout expires"""
        response = self.web_server.http_get(uri="/test_no_reply_timeout")
        self.assertEqual(response.status_code, 200)
        self.assertIs(response.json(), True)
        self.assert_job_timed_out("no-reply timeout")
