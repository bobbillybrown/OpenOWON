# Tests on a real meter

Tests for [OpenOWON](https://github.com/halucinatedhex/OpenOWON) that others can check and repeat, each with its results.

- [probe-turns](probe-turns/): does the way back to 50 mV take longer each time on DC volts, AUTO?
- [count-readings](count-readings/): how many readings does a 15 ms recording lose, and how long does one take?
- [swap-capacitors](swap-capacitors/): is the first value of a capacitor on 5 mF right? With every reading of my runs.
- [capacitance-on-auto](capacitance-on-auto/): how long does the first value of a capacitor take on auto? With every reading of my runs.
- [lost-queries](lost-queries/): how many serial queries get no answer while the meter records?
- [recording-rate](recording-rate/): does a recording keep its interval after a full 15 ms one, and when the screen dims? With every count of my runs.
- [link-tail](link-tail/): does an install through the Link lose the end of the image? Emulated on a computer, with one check on my meter.

`relay-board.jpg` and `relay-board-resistors.jpg`: the boards that switch capacitors and resistors onto the meter, one after another. These tests don't need them.
