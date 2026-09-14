GNU screen with experimental modifications
==========================================

How 5.0.2 vanilla source code was obtained
------------------------------------------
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


Modifications
-------------
### Regex search in copy mode
Pressing `R` toggles between regex and literal string (original) search modes.

If `ignorecase` is on, the regex search is case insensitive as well.

`regexsearch on` may be added to the configuration file to be the default search mode.

#### TODOs
- Add tests to be run upon `make check`


Building and installing
-----------------------
Check out <https://github.com/evertonen/gnu-screen-builder>.

That repository has been created to build this one (including the manual pages)
inside a container with all build dependencies, and to create installation packages.

