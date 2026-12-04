<?php

namespace Classes;

class RpcJobRequest implements \KphpJobWorkerRequest
{
  public string $actor = '';
  public int $id = 0;
}
