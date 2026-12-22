--TEST--
ReflectionProperty raw access diagnostics for virtual properties with a single hook
--FILE--
<?php

class Test
{
    public $getOnly { get => 42; }
    public $setOnly { set {} }
}

$object = new Test();
foreach (['getOnly', 'setOnly'] as $name) {
    $property = new ReflectionProperty(Test::class, $name);

    try {
        $property->setRawValue($object, 42);
    } catch (Throwable $e) {
        echo $e::class, ': ', $e->getMessage(), "\n";
    }

    try {
        var_dump($property->getRawValue($object));
    } catch (Throwable $e) {
        echo $e::class, ': ', $e->getMessage(), "\n";
    }
}

?>
--EXPECT--
Error: Property Test::$getOnly is virtual and get-only, so it cannot be written
Error: Property Test::$getOnly has no backing value and cannot be used with getRawValue()
Error: Property Test::$setOnly has no backing value and cannot be used with setRawValue()
Error: Property Test::$setOnly is virtual and set-only, so it cannot be read
