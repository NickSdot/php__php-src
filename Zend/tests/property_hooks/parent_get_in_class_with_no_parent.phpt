--TEST--
Using parent::$prop::get() in class with no parent
--FILE--
<?php

class Foo {
    public $prop {
        get => parent::$prop::get();
    }
}

$foo = new Foo();
try {
    var_dump($foo->prop);
} catch (Error $e) {
    echo $e->getMessage(), "\n";
}

?>
--EXPECT--
Property Foo::$prop cannot call parent::$prop::get() because the class has no parent
