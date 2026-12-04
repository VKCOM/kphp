from . import JobWorkersApiTestCase


class TestNestedJobs(JobWorkersApiTestCase):
    @classmethod
    def extra_class_setup(cls):
        super().extra_class_setup()
        if not cls.should_use_k2():
            cls.web_server.update_options({"--workers-num": 8})

    def test_nested_jobs(self):
        """verify that a chain of three jobs forwards the response through every level"""
        response = self.web_server.http_post(
            uri="/test_nested_jobs",
            json={"values": [3, -4, 8], "label": "nested job"},
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {
            "job_count": 3,
            "response": {"values": [9, 16, 64], "label": "NESTED JOB", "sum": 7},
        })

    def test_nested_shared_jobs(self):
        """verify that jobs can forward a common shared data instance to nested jobs"""
        response = self.web_server.http_post(
            uri="/test_nested_shared_jobs",
            json={
                "values": [3, -2, 7, -4],
                "jobs": {
                    "first": {"offset": 0, "limit": 2, "label": "first range"},
                    "second": {"offset": 2, "limit": 2, "label": "second range"},
                },
            },
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {
            "first": {"values": [9, 4], "label": "FORWARDED FIRST RANGE", "sum": 1},
            "second": {"values": [49, 16], "label": "FORWARDED SECOND RANGE", "sum": 3},
        })
