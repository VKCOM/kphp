from .. import JobWorkersTestCase


class JobWorkersApiTestCase(JobWorkersTestCase):
    @classmethod
    def extra_class_setup(cls):
        if not cls.should_use_k2():
            cls.web_server.update_options({
                "--workers-num": 4,
                "--job-workers-ratio": 0.5,
            })
