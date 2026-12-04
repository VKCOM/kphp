<?php

namespace Classes;

class JobRequest implements \KphpJobWorkerRequest
{
  /** @var int[] */
  public array $values = [];
  public string $label = '';
  public bool $no_reply = false;
}
