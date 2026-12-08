<?php

namespace Classes;

class ExceptionJobRequest implements \KphpJobWorkerRequest
{
  public ?\Exception $builtin_exception = null;
  public ?CustomJobException $custom_exception = null;
  public ?\Exception $polymorphic_exception = null;
  public ?\Throwable $builtin_throwable = null;
  public string $cache_key = '';
}
