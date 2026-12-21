--TEST--
set $value parameter variance
--FILE--
<?php

class Test {
    public X $prop {
        set(Y $prop) {}
    }
}

interface X {}
interface Y {}

?>
--EXPECTF--
Fatal error: Property Test::$prop has a set hook parameter $prop incompatible with the property type in %s on line %d
