--TEST--
ReflectionProperty raw access diagnostics for virtual properties with a single hook
--FILE--
<?php

class Test {
    public $getOnly { get => 42; }
    public $setOnly { set {} }
}

$object = new Test();
foreach (['getOnly', 'setOnly'] as $name) {
    $property = new ReflectionProperty(Test::class, $name);
    try {
        $property->setRawValue($object, 42);
    } catch (Error $e) {
        echo $e->getMessage(), "\n";
    }
    try {
        var_dump($property->getRawValue($object));
    } catch (Error $e) {
        echo $e->getMessage(), "\n";
    }
}

?>
--EXPECT--
Property Test::$getOnly is virtual and get-only, so it cannot be written
Property Test::$getOnly has no backing value and cannot be used with getRawValue()
Property Test::$setOnly has no backing value and cannot be used with setRawValue()
Property Test::$setOnly is virtual and set-only, so it cannot be read
