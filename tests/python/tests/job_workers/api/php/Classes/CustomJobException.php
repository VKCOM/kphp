<?php

namespace Classes;

class CustomJobException extends \RuntimeException
{
  public string $details = '';
}
