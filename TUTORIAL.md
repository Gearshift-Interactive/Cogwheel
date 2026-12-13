# Statements

**All** statements require a trailing semicolon.

# Data Types

## Numeric

There are 3 numeric data types:
- `int`: signed integer
- `uint`: unsigned integer
- `float`: floating point number

All of them are 64 bits long.
Number literals are also typed:
- `12i 547i 23i`: int
- `12u 547u 23u`: uint
- `12.4 547f 23.0f`: float
- `12 547 23`: int by default, can be uint

You can cast these types with classical C-style cast:
- `(int)12u`: `12`
- `(float)(12u - (uint)8)`: `4.0f`

There are multiple infix math operations:
- **Addition**: `+`
- **Subtraction**: `-`
- **Multiplication**: `*`
- **Division**: `/`
- **Power**:  `^`

All arithmetic infix operations can only be performed on two numbers of the same type:
- `53u - 12u`: OK
- `24.23 * 32.9f`: OK
- `53 + 16u`: OK
- `56u / 5.23f`: ERR

## Boolean

There is `boolean` data type, that can only store two states: `true` or `false`.
There are also `and` and `or` infix and `not` prefix operators.

There are also these operators for numeric comparison that all always return boolean:
- `==`: Equal
- `!=`: Not equal
- `>`: Greater than
- `<`: Less than
- `>=`: Greater than or equal to
- `<=`: Less than or equal to

# Character

Character value stores a single string character.
```
'w', 'b', 'ё', 'عَ'
```
Characters support following escapse sequences:
- `\a`: Alert
- `\b`: Backspace
- `\f`: Formfeed Page Break
- `\n`: Newline
- `\r`: Carriage Return
- `\t`: Horizontal tab
- `\v`: Vertical tab
- `\\`: Backslash
- `\'`: Apostrophe

# Variables

You can declare a variable with `def` keyword, followed by its name, optionally a colon with a type, an equal sign and a value:
```
def myVar: int = 12;
```
Variables should always be initialized. The language doesn't allow uninitialized variables.
Variables are immutable (constant) by default. You can use `mut` to make them mutable.
```
def let: int = 0;
let = let + 1; // ERR

def mut let2: int = 0;
let2 = let2 + 1; // OK
```
Assignment as well as declaration return the set variable value, so you can do stuff like this:
```
def variable = def mut variable3 = 2u = def mut variable2 = 12u;
variable2 = variable3 = variable2 + 8;
```
You can also declare a variable without specifying it's type, it will be inferred at compile time:
```
def something = 10; // int
def somethingTheSequel = new [10u; 0u]; // uint[]
```

# Arrays

Arrays are a sequence of values with fixed size.
```
def testArray = new [ 5u; 12 ];
exit testArray[2];
```
In this case all 5 elements of the array will be initialized with value of 12.
You can also specify the exact init values of each element
```
def someArray = new [ 2u, 4u, 8u ];
```
If you need to explicitly specify the type of array item, you can use `with` keyword:
```
def someArray = new [ 2, null, 8 ] with uint?;
```
You can also initialize arrays with no values, but this will require to specify the type of the item:
```
def someArray = new [] with uint?;
```
You can use `#` operator to get the amount of elements in the given array.

Array indexes and sizes can only be of type `uint`

Arrays can also be concatenated:
```
def numbers1 = new [ 1, 2, 3 ];
def numbers2 = new [ 4, 5, 6 ];
def numbers = numbers1 + numbers2;
// 1, 2, 3, 4, 5, 6
```
and repeated:
```
def numbers1 = new [ 1, 2, 3 ];
def numbers = numbers1 * 2;
// 1, 2, 3, 1, 2, 3
```
`numbers` is a new array, with values from old ones shallowly copied. Old arrays are not modified.

# Strings

Strings are basically nonexistent in this language at runtime. All strings are
just a bunch of syntactical sugar: Strings here are basically an array of characters:
```
def string: char[] = "Hello, Engineer!";
```
That's it.
Strings can also accept all chars escape sequences, but `\'` was replaced with `\"`.

# Stringification

There is an operator, that converts every atomic type (except char) into a string with its representations:
```
def string1: char[] = $12;
def string2: char[] = $false;
```

# Options

Option is a kind of value, that can have either an actual value of given type or `null`.
```
def request: int? = null;
//              ^ indicates option
```
You can't use this kind of value directly. To use it you need to **unwrap** it with `!`:
```
def number: int = request!;
```
Unwrap operator will throw a runtime error, if the given value contains `null`.
To avoid that you can use **check** operator: `?`, that will return `true`, if the value is
present and `false` when its `null`:
```
def present: boolean = request?;
```

# Free Blocks

Free blocks can be used as an expression:
```
def variable: int = {
	def mut inner: int = 10;
	inner = inner + 1;
	yield inner;
} + 1;
```
Block itself creates a new scope, and returns the yielded value.

# Type aliases

You can create type aliases to an existing type like this:
```
alias VectorItem = float;
alias Vector = VectorItem[];
alias Vector2d = VectorItem[2];
alias Vector3d = VectorItem[3];
alias VectorAction = VectorItem(VectorItem, VectorItem);
```
Then you can use them as any other type:
```
def vector: Vector = /***/;
def vector3: Vector3d = /***/;
```

# If expression

If expression evaluates to different branches depending on the result of the given condition.
```
def cond: boolean = true;
def value: int = if(cond) 1 else 2;
// if statement used in an expression is required to have "else" branch

// you can ommit () when using block
if cond {
	exit 12;
};
// free if statement can have "then" branch only

// you can also ommit () when the branch starts with a keyword
// if invalid exit 1;
```

# While loop

While loop executes an expression while the given condition returns `true`.
```
def TARGET: int = 10;
def mut current: int = 0;
while(current < TARGET)
	current = current + 1;
exit current;  // 10
```
You can also use `break` to immediately exit out of the loop.
```
while current < TARGET
{
	if current == 5 break;
	current = current + 1;
};
```
You can also break the loop with a specific value, that will be returned.
But in this case you will also need to provide the `else` block:
```
def mut i: int = 0;
exit while i < 100 {
	i = i + 1;
	if i == 50 break 0;
} else -1;
```
`else` block evaluates when the loop was executed without `break`s, or wasn't executed at all.

# Functions

Functions can be created with **function literals**. There are two kinds of functions:
- Expression functoins
Evaluate an expression after an arrow
```
// return type inferred
def addFunc = (a: int, b: int) -> a + b;
// explicit return type
def addFunc = (a: int, b: int): int -> a + b;
```
- Block functions
Evaluate a block with no arrow and use `return` keyword
```
def addFunc = (a: int, b: int): int {
	return a + b;
};
// note, that in case of block functions when return type is not specified it is not inferred,
// but treated as void
```
And then function can be called:
```
exit addFunc(3, 51);
```
Functions are first-class sitizens, so they can be passed around like every other value.
To annotate function type you can use this syntax:
```
def addFunc: int(int, int) = (a: int, b: int) -> a + b;
```
It is important to note, that function arguments also can be mutable or immutable.
```
def sort = (mut array: int[] , condition: boolean(int, int)) -> { ... };
//          ^^^
def mut array1: int[] = new [ ... ];
def     array2: int[] = new [ ... ];
def basicCondition = (a: int, b: int) -> a > b;

sort(array1, basicCondition); // OK
sort(array2, basicCondition); // ERR
```
You cannot pass immutable reference variables as a mutable function argument.
Functions are also closures. That means that you can use variables declared outside of function body:
```
def mut globalValue = 0;

def increment = () -> globalValue = globalValue + 1;

increment();
increment();
increment();

exit globalValue; // 3
```
```
def add = (a: int) -> (b: int) -> a + b;
exit add(2)(4);
```

## Variadic arguments

You can define a variadic argument using elipsis:
```
def sum = (values: int...) -> { /* * */ };
```
This will create a regular array, containing all the variadics.
Here is an example of a basic variadic function:
```
def sum = (a: int, values: int...) -> {
    def mut result = a;
    def mut i = 0u;
    while i < #values
    {
        result = result + values[i];
        i = i + 1;
    };
    yield result;
};
```
Variadic argument must be the last argument.

# Modules

You can separate your project into multiple different files. Each file is a module.
```
// string.cog
public alias String = char[];
public def print = (strs: String...) -> {
    def mut j = 0u;
    while j < #strs
    {
        def str = strs[j];
        def mut i = 0;
        while i < #str
        {
            putChar(str[i]);
            i = i + 1;
        };
        j = j + 1;
    };
};
public def println = (strs: String...) -> {
    def mut i = 0u;
    while i < #strs
    {
        print(strs[i]);
        i = i + 1;
    };
    putChar('\n');
};
```
```
// main.cog
import string;
string::println("hello, world!");
```
In this example module `main.cog` imports `string.cog` module with `import` keyword. In `string.cog`
functions `print` and `println` are declared `public`, that means, that they can be accessed from
outside of this module. All imported modules are namespaced, so you need to prefix modules public
values with its name.

You can also import a module with a pseudoname:
```
import string as str;
str::println("Hello, World!");
```
Or you can import items selectively:
```
import string::{println, /* ... */};
println("Hello, World!");
```
Or use wildcard syntax which will import everything:
```
import string::*;
println("Hello, World!");
// this still works
string::println("Hello, World!");
```

## Transitive import

By default whatever the module imported is not seen by other modules importing it. To make the import transitive, use `public` keyword:
```
// string.cog
public alias String = char[];
public def print = /* ... */
```
```
// util.cog
public import string;
public def slice = (source: string::String, from: uint, to: uint) -> /* ... */
```
```
// main.cog
import util;
def src = "Hello, World!";
string::print(util::slice(src, 0, 4));
```
With wildcard public import the given module also inherits imported symbols:
```
// string.cog
public alias String = char[];
public def print = /* ... */
```
```
// util.cog
public import string::*;
public def slice = (source: string::String, from: uint, to: uint) -> /* ... */
```
```
// main.cog
import util;
def src = "Hello, World!";
util::print(util::slice(src, 0, 4));
```

# `exit`

`exit` keyword lets you immediately close the program with the given exit code.
```
def var1: int = 12 + 24;
def var2: uint = 100 - (uint)var1;
exit (int)var2;
```
