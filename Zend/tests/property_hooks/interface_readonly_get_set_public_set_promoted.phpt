--TEST--
Readonly promoted public(set) property cannot implement set hook of get/set interface property
--FILE--
<?php

interface I {
    public int $prop { get; set; }
}

class C implements I {
    public function __construct(public public(set) readonly int $prop) {}
}

?>
--EXPECTF--
Fatal error: Property C::$prop must be writable to satisfy I::$prop, but is readonly in %s on line %d
