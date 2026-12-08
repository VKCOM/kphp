<?php

namespace Classes;

/** @kphp-immutable-class */
class ExceptionTraceHolder
{
  /** @var string[][] */
  public array $trace;

  /** @param string[][] $trace */
  public function __construct(array $trace)
  {
    $this->trace = $trace;
  }
}
