<?php

namespace Classes;

class NestedJobRequest implements \KphpJobWorkerRequest
{
  public ?JobRequest $request = null;
  public int $depth = 0;
}
