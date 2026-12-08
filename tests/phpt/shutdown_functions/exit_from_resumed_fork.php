@ok
<?php

#ifndef KPHP
echo "child exit\nshutdown started\nshutdown exit\n";
return;
#endif

function exit_after_suspending(int $code): int {
  sched_yield();
  if ($code === 0) {
    exit("child exit\n");
  }
  return $code;
}

function old_fork(): int {
  sched_yield_sleep(0.001);
  echo "old fork resumed\n";
  return 42;
}

function shutdown_fork(): int {
  sched_yield_sleep(0.02);
  return 17;
}

register_shutdown_function(function () {
  echo "shutdown started\n";
  $f = fork(shutdown_fork());
  wait_concurrently($f);
  exit("shutdown exit\n");
});
register_shutdown_function(function () {
  echo "second shutdown callback ran\n";
});

$exiting = fork(exit_after_suspending(0));
fork(old_fork());
wait_concurrently($exiting);
echo "main resumed\n";
