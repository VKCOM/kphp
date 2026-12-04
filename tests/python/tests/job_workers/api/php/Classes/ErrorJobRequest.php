<?php

namespace Classes;

class ErrorJobRequest implements \KphpJobWorkerRequest
{
  public string $error_type = '';
}
