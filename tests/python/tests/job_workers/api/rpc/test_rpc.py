from pathlib import Path

from python.lib.kphp_server import KphpServer
from python.lib.port_generator import get_port
from .. import JobWorkersApiTestCase


class TestJobWorkerRpc(JobWorkersApiTestCase):
    rpc_server = None

    @classmethod
    def extra_class_setup(cls):
        super().extra_class_setup()
        if cls.should_use_k2():
            cls.web_server.update_options({
                "--rpc-connection-pools": f"rpc=127.0.0.1:{cls.web_server.rpc_port}",
            })
            cls.job_rpc_actor = "rpc"
            cls.client_rpc_actor = "rpc"
        else:
            # legacy kphp rpc workers accept only one active connection each
            cls.web_server.update_options({"--workers-num": 2})
            rpc_dir = Path(cls.web_server_working_dir) / "rpc"
            rpc_dir.mkdir()
            cls.rpc_server = KphpServer(cls.web_server_bin, str(rpc_dir))
            job_rpc_port = cls.rpc_server.rpc_port
            client_rpc_port = get_port()
            cls.rpc_server.update_options({
                "--http-port": None,
                "--rpc-port": f"{job_rpc_port},{client_rpc_port}",
                "--workers-num": 2,
            })
            cls.rpc_server.start()
            cls.job_rpc_actor = str(job_rpc_port)
            cls.client_rpc_actor = str(client_rpc_port)

    @classmethod
    def extra_class_teardown(cls):
        if cls.rpc_server is not None:
            cls.rpc_server.stop()

    def test_job_with_rpc_query(self):
        """verify that a job worker resumes after receiving an rpc response"""
        response = self.web_server.http_post(
            uri="/test_job_with_rpc_query",
            json={"actor": self.job_rpc_actor, "id": 42},
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), 42)

    def test_job_with_rpc_query_and_rpc_request_between(self):
        """verify that a client rpc request does not interfere with a job worker rpc request and response"""
        response = self.web_server.http_post(
            uri="/test_job_with_rpc_query_and_rpc_request_between",
            json={
                "job_actor": self.job_rpc_actor,
                "client_actor": self.client_rpc_actor,
                "job_id": 42,
                "client_id": -17,
            },
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json(), {"job_result": 42, "client_result": -17})
