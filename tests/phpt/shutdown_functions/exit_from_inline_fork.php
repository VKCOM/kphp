@ok
<?php

#ifndef KPHP
echo "child exit\nshutdown started\nshutdown done\n";
return;
#endif

function stays_pending(): int {
  sched_yield();
  echo "old fork resumed\n";
  return 1;
}

function exit_from_fork(int $code): int {
  if ($code === 0) {
    exit("child exit\n");
  }
  return $code;
}

function launch_exiting_fork(): int {
  fork(exit_from_fork(0));
  echo "fork caller resumed\n";
  return 1;
}

function shutdown_fork(): int {
  sched_yield_sleep(0.02);
  return 1;
}

fork(stays_pending());
register_shutdown_function(function () {
  echo "shutdown started\n";
  $f = fork(shutdown_fork());
  wait_concurrently($f);
  echo "shutdown done\n";
});
fork(launch_exiting_fork());
echo "main resumed\n";
