<?php

namespace Classes;

class SharedJobRequest implements \KphpJobWorkerRequest
{
  public ?SharedData $shared_data = null;
  public int $offset = 0;
  public int $limit = 0;
  public string $label = '';
  public float $delay_sec = 0.0;
  public bool $copy_shared_data = false;
  public bool $forward_to_job = false;
  public bool $read_after_response = false;
  public string $cache_key = '';
  public mixed $payload = null;
}
