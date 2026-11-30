@ok
<?php

function kphp_mkdir_test()
{
    $tmp_dir = "/tmp";

    $kphp_mkdir_tmp = $tmp_dir . "/kphp_mkdir_tmp" . mt_rand(0, PHP_INT_MAX);
    var_dump(mkdir($kphp_mkdir_tmp));
    var_dump(!realpath($kphp_mkdir_tmp));

    $kphp_mkdir_tmp_recursive = $tmp_dir . "/kphp_mkdir_tmp_recursive" . mt_rand(0, PHP_INT_MAX);
    $kphp_mkdir_tmp_recursive_collector = $kphp_mkdir_tmp_recursive;
    for ($i = 1; $i <= 4; $i++) {
        $kphp_mkdir_tmp_recursive_collector = $kphp_mkdir_tmp_recursive_collector . '/' . $i;
    }
    var_dump(mkdir($kphp_mkdir_tmp_recursive_collector));
    var_dump(!realpath($kphp_mkdir_tmp_recursive_collector));

    var_dump(mkdir($kphp_mkdir_tmp_recursive_collector, 0777, true));
    $kphp_mkdir_tmp_recursive_collector = $kphp_mkdir_tmp_recursive;
    for ($i = 1; $i <= 4; $i++) {
        $kphp_mkdir_tmp_recursive_collector = $kphp_mkdir_tmp_recursive_collector . '/' . $i;
        var_dump(!realpath($kphp_mkdir_tmp_recursive_collector));
    }
}

kphp_mkdir_test();
