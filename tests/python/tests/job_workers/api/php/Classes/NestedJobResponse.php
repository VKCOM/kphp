<?php

namespace Classes;

class NestedJobResponse implements \KphpJobWorkerResponse
{
  public ?JobResponse $response = null;
  public int $job_count = 0;
}
