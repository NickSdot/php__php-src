--TEST--
set $value parameter variance
--FILE--
<?php

class Test {
    public string $prop {
        set($prop) {}
    }
}

?>
--EXPECTF--
Fatal error: Property Test::$prop has a set hook parameter $prop incompatible with the property type in %s on line %d
