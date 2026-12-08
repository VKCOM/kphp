<?php

namespace Classes;

class ExceptionJobResponse implements \KphpJobWorkerResponse
{
  public ?\Exception $builtin_exception = null;
  public ?CustomJobException $custom_exception = null;
  public ?\Exception $polymorphic_exception = null;
  public ?\Throwable $builtin_throwable = null;
}
