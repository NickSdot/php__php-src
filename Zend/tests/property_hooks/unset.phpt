--TEST--
Hooked properties cannot be unset
--FILE--
<?php

class Test {
    public $prop {
        get { return $this->prop; }
        set { $this->prop = $value; }
    }

    public function __unset($name) {
        echo "Never reached\n";
    }
}

$test = new Test;
$test->prop = 42;
try {
    unset($test->prop);
} catch (Error $e) {
    echo $e->getMessage(), "\n";
}
var_dump($test->prop);

?>
--EXPECT--
Property Test::$prop has hooks and cannot be unset
int(42)
