GNU screen with experimental modifications
==========================================

Why?
Because I have been a daily user of GNU screen for many years,
and regex search in copy mode is a feature I was missing.
I also have other ideas for improvements,
but regex search in copy mode is what I missed the most.

Why hasn't it been submitted to the official project?
Not yet, because it's experimental,
I need to use it for a while, implement some tests, etc,
you can help me with that :)


Original source code
---------------------
### How 5.0.2 was obtained
```
$ ls -A
.git
$ wget https://ftp.gnu.org/gnu/screen/screen-5.0.2.tar.gz 2> /dev/null
$ ls -A
.git  screen-5.0.2.tar.gz
$ sha256sum screen-5.0.2.tar.gz
ca9a2c7e240919bc7ac12124593ae4529bb4eb5f7349d8857829b7e3f0b3b332  screen-5.0.2.tar.gz
$ tar -xf screen-5.0.2.tar.gz
$ ls -A
.git  screen-5.0.2  screen-5.0.2.tar.gz
$ rm screen-5.0.2.tar.gz
$ git add screen-5.0.2
$
```

### How 5.0.3 was obtained
```
$ wget https://ftp.gnu.org/gnu/screen/screen-5.0.3.tar.gz 2>/dev/null
$ sha256sum screen-5.0.3.tar.gz
941c98ffecdca4bff4bbd1cd6f08fbd18967353affc46521040a999dafbd39a2  screen-5.0.3.tar.gz
$ tar -xf screen-5.0.3.tar.gz
$ rm screen-5.0.3.tar.gz
$ git add screen-5.0.3
$
```
And after committing it:
```
git clean -fdx screen-5.0.3
```


Modifications
-------------
### Regex search in copy mode
Pressing `R` toggles between regex and literal string (original) search modes.

It applies to the vi-like searches `/` and `?` (and `n`/`N` to repeat them),
not to the emacs-like incremental searches `C-s` and `C-r`, which stay literal.

If `ignorecase` is on, the regex search is case insensitive as well.

`regexsearch on` may be added to the configuration file to be the default search mode.

#### Reason why
I know it's possible to dump the scrollback history to a file and use a separate program,
but having the feature built in and available right away is more convenient.

#### Tests
`make check` runs `tests/test-search`, which covers both the literal and the regex searches.
The tests need glibc (upstream's tests already do), but the feature itself also works with musl,
where GNU extensions like `\<` and `\b` aren't available.


Building and installing
-----------------------
Check out <https://github.com/evertonen/gnu-screen-builder>.

That repository has been created to build this one (including the manual pages)
inside a container with all build dependencies, and to create installation packages.

