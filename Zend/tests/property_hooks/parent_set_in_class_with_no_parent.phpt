--TEST--
Using parent::$prop::set() in a class with no parent
--FILE--
<?php

class Foo {
    public $prop {
        set { parent::$prop::set($value); }
    }
}

$foo = new Foo();
try {
    $foo->prop = 42;
} catch (Error $e) {
    echo $e->getMessage(), "\n";
}

?>
--EXPECT--
Property Foo::$prop cannot call parent::$prop::set() because the class has no parent
