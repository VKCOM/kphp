<?php

namespace Classes;

class SharedDataResponse implements \KphpJobWorkerResponse
{
  public ?SharedData $shared_data = null;
  public string $text = '';
  public mixed $payload = null;
}
