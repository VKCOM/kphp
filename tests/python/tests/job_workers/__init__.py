from pathlib import Path

from python.lib.testcase import WebServerAutoTestCase


class JobWorkersTestCase(WebServerAutoTestCase):
    @classmethod
    def extra_kphp2cpp_options(cls):
        php_dir = Path(cls.test_dir).resolve() / "php"
        common_php_dir = Path(__file__).resolve().parent / "common" / "php"
        return {"KPHP_INCLUDE_DIR": f"{php_dir}:{common_php_dir}"}
