<?php

namespace Classes;

class JobResponse implements \KphpJobWorkerResponse
{
  /** @var int[] */
  public array $values = [];
  public string $label = '';
  public int $sum = 0;
}
