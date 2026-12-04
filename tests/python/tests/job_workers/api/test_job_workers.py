from . import JobWorkersApiTestCase


class TestJobWorkers(JobWorkersApiTestCase):
    def test_round_trip(self):
        """verify that a job receives the request and returns the expected response"""
        response = self.web_server.http_post(
            uri="/test_round_trip",
            json={"values": [2, -3, 5], "label": "job request"},
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {
            "values": [4, 9, 25],
            "label": "JOB REQUEST",
            "sum": 4,
        })

    def test_start_multi(self):
        """verify that multiple jobs return the correct responses under their original keys"""
        response = self.web_server.http_post(
            uri="/test_start_multi",
            json={
                "first": {"values": [2, -3, 5], "label": "first job"},
                "second": {"values": [7, 0], "label": "second job"},
                "third": {"values": [-4, -2], "label": "third job"},
            },
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {
            "first": {"values": [4, 9, 25], "label": "FIRST JOB", "sum": 4},
            "second": {"values": [49, 0], "label": "SECOND JOB", "sum": 7},
            "third": {"values": [16, 4], "label": "THIRD JOB", "sum": -6},
        })

    def test_start_no_reply(self):
        """verify that a no-reply job can read its request after the client finishes"""
        response = self.web_server.http_post(
            uri="/test_start_no_reply",
            json={"values": [12, -5, 8], "label": "no reply"},
        )
        self.assertEqual(response.status_code, 200)
        self.assertIs(response.json(), True)
        self.web_server.assert_log(["no-reply job finished: NO REPLY, sum = 15"], timeout=10)
