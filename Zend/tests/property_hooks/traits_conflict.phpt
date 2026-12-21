--TEST--
Trait property hook conflict
--FILE--
<?php

trait T {
    public $prop {
        get { echo __METHOD__, "\n"; }
        set { echo __METHOD__, "\n"; }
    }
}

class C {
    use T;

    public $prop {
        get { echo __METHOD__, "\n"; }
        set { echo __METHOD__, "\n"; }
    }
}

?>
--EXPECTF--
Fatal error: Property C::$prop has conflicting hook declarations from C and T in %s on line %d
