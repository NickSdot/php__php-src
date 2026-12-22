--TEST--
Readonly promoted property cannot implement set hook of get/set abstract property
--FILE--
<?php

abstract class A {
    protected abstract int $prop { get; set; }
}

class C extends A {
    public function __construct(protected readonly int $prop) {}
}

?>
--EXPECTF--
Fatal error: Property C::$prop must be writable to satisfy A::$prop, but is readonly in %s on line %d
