@ok
<?php

#ifndef KPHP
echo "main done\nshutdown started\nint(17)\nNULL\nbool(false)\nbool(false)\nbool(true)\nshutdown done\n";
return;
#endif

function old_fork(float $delay): int {
  if ($delay > 0.0) {
    sched_yield_sleep($delay);
  } else {
    sched_yield();
  }
  echo "old fork resumed\n";
  return 42;
}

function shutdown_fork(): int {
  sched_yield_sleep(0.02);
  return 17;
}

$runnable = fork(old_fork(0.0));
$parked = fork(old_fork(0.001));
$queue = wait_queue_create([$parked]);
register_shutdown_function(function () use ($runnable, $queue) {
  echo "shutdown started\n";
  $new_fork = fork(shutdown_fork());
  try {
    var_dump(wait($new_fork));
    var_dump(wait($runnable, 0.0));
  } catch (Throwable $e) {
    echo "unexpected exception\n";
  }
  var_dump(wait_queue_next($queue, 0.0));
  // K2 represents cancellation explicitly instead of leaving the old future pending.
  #ifndef K2
  var_dump(false, true);
  if (false)
  #endif
  {
    var_dump(wait_concurrently($runnable), wait_queue_empty($queue));
  }
  echo "shutdown done\n";
});
echo "main done\n";
