from uuid import uuid4

from . import JobWorkersApiTestCase


class TestSharedData(JobWorkersApiTestCase):
    def test_start_multi_shared_data(self):
        """verify that jobs process different ranges of the same shared data without changing the requests"""
        response = self.web_server.http_post(
            uri="/test_start_multi_shared_data",
            json={
                "values": [3, -2, 7, 10, 0, -4],
                "jobs": {
                    "first": {"offset": 0, "limit": 2, "label": "first range"},
                    "second": {"offset": 2, "limit": 3, "label": "second range"},
                    "third": {"offset": 5, "limit": 1, "label": "third range"},
                },
            },
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {
            "first": {"values": [9, 4], "label": "FIRST RANGE", "sum": 1},
            "second": {"values": [49, 100, 0], "label": "SECOND RANGE", "sum": 17},
            "third": {"values": [16], "label": "THIRD RANGE", "sum": -4},
        })

    def test_start_multi_shared_data_wait_queue(self):
        """verify that collecting shared data job responses in completion order does not interfere with common memory cleanup"""
        response = self.web_server.http_post(
            uri="/test_start_multi_shared_data_wait_queue",
            json={
                "values": [3, -2, 7, 10, 0, -4],
                "jobs": {
                    "slow": {"offset": 0, "limit": 2, "label": "slow", "delay_sec": 1.0},
                    "fast": {"offset": 2, "limit": 4, "label": "fast", "delay_sec": 0.1},
                },
            },
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), [
            {"values": [49, 100, 0, 16], "label": "FAST", "sum": 13},
            {"values": [9, 4], "label": "SLOW", "sum": 1},
        ])

    def test_start_multi_different_shared_data(self):
        """verify that different shared data instances are rejected without changing the requests"""
        response = self.web_server.http_get(uri="/test_start_multi_different_shared_data")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), [])
        if not self.should_use_k2():
            self.web_server.assert_log(["different shared memory pieces"], timeout=10)

    def test_read_shared_data_after_response(self):
        """verify that jobs can read their requests and common shared data after the client receives all responses"""
        response = self.web_server.http_post(
            uri="/test_read_shared_data_after_response",
            json={
                "values": [3, -2, 7, 10, 0, -4],
                "jobs": {
                    "first": {"offset": 0, "limit": 2, "label": "first range"},
                    "second": {"offset": 2, "limit": 4, "label": "second range"},
                },
            },
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {
            "first": {"values": [], "label": "", "sum": 0},
            "second": {"values": [], "label": "", "sum": 0},
        })
        self.web_server.assert_log([
            "post-response job finished: FIRST RANGE, sum = 1",
            "post-response job finished: SECOND RANGE, sum = 13",
        ], timeout=10)

    def test_start_multi_partial_failure(self):
        """verify that a failed request does not prevent other jobs from using the shared data"""
        response = self.web_server.http_post(
            uri="/test_start_multi_partial_failure",
            json={"values": [3, -2, 7]},
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {
            "first": {"values": [9], "label": "FIRST", "sum": 3},
            "invalid": False,
            "third": {"values": [49], "label": "THIRD", "sum": 7},
        })
        if not self.should_use_k2():
            self.web_server.assert_log([
                "objects inside mixed are not supported",
                "too big request",
            ], timeout=10)

    def test_start_multi_missing_shared_data(self):
        """verify that a batch with both present and missing shared data is rejected"""
        response = self.web_server.http_get(uri="/test_start_multi_missing_shared_data")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), [])
        if not self.should_use_k2():
            self.web_server.assert_log(["different shared memory pieces"], timeout=10)

    def test_start_multi_invalid_shared_data(self):
        """verify that an unsupported common shared object prevents the entire batch from starting"""
        response = self.web_server.http_get(uri="/test_start_multi_invalid_shared_data")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), [])
        if not self.should_use_k2():
            self.web_server.assert_log([
                "objects inside mixed are not supported",
                "too big request",
            ], timeout=10)

    def test_start_multi_all_invalid_requests(self):
        """verify that all invalid requests are rejected even when the common shared data is valid"""
        response = self.web_server.http_post(
            uri="/test_start_multi_all_invalid_requests",
            json={"values": [3, -2, 7]},
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"first": False, "second": False})
        if not self.should_use_k2():
            self.web_server.assert_log(2 * [
                "objects inside mixed are not supported",
                "too big request",
            ], timeout=10)

    def test_copy_shared_data_to_response(self):
        """verify that shared objects and their individual fields are copied into client memory"""
        shared_data = {
            "values": [12, -5, 8, 0],
            "text": "a dynamic shared string",
            "payload": {"nested key": [12, "nested string", {"another key": "another value"}]},
        }
        response = self.web_server.http_post(
            uri="/test_copy_shared_data_to_response",
            json=shared_data,
        )
        self.assertEqual(response.status_code, 200)
        expected = {
            "shared_data": shared_data,
            "text": shared_data["text"],
            "payload": shared_data["payload"],
        }
        self.assertEqual(response.json(), [expected, expected])

    def test_copy_shared_data_to_instance_cache(self):
        """verify that shared objects copied into instance cache survive the original requests"""
        shared_data = {
            "values": [12, -5, 8, 0],
            "text": "a cached shared string",
            "payload": {"nested key": [12, "nested string", {"another key": "another value"}]},
        }
        cache_keys = [f"job_worker_test_{uuid4().hex}" for _ in range(2)]
        response = self.web_server.http_post(
            uri="/test_store_shared_data_in_cache",
            json={**shared_data, "cache_keys": cache_keys},
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), True)

        response = self.web_server.http_post(
            uri="/test_fetch_shared_data_from_cache",
            json={"cache_keys": cache_keys},
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), [shared_data, shared_data])

    def test_copy_instance_cache_data_to_job(self):
        """verify that data from instance cache is copied through a job into client memory"""
        shared_data = {
            "values": [4, -7, 15],
            "text": "a cached job request string",
            "payload": {"nested key": [7, "nested string", {"another key": "another value"}]},
        }
        response = self.web_server.http_post(
            uri="/test_copy_cached_data_to_job",
            json={**shared_data, "cache_key": f"job_worker_test_{uuid4().hex}"},
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), shared_data)
