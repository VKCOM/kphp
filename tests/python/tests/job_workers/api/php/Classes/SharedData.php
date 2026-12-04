<?php

namespace Classes;

/** @kphp-immutable-class */
class SharedData implements \KphpJobWorkerSharedMemoryPiece
{
  /** @var int[] */
  public array $values = [];
  public string $text = '';
  public mixed $payload = null;

  /**
   * initialize the common data used by all jobs
   * @param int[] $values
   */
  public function __construct(array $values, string $text = '', mixed $payload = null)
  {
    $this->values = $values;
    $this->text = $text;
    $this->payload = $payload;
  }
}
