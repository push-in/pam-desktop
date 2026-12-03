# A terminal bound to a channel: output, title, bell, resize, keys, exit.
register sh1
output sh1 hello\r\n
root 1
create 1 0 View
create 2 1 Terminal
prop 2 2044 s sh1
prop 2 8 s 4,6,4,6
layout 1 0 0 400 300
layout 2 10 20 300 200
prop 2 2049 b 1
prop 2 2050 b 1
prop 2 2051 b 1
prop 2 2052 b 1
settle
grid 2
output sh1 \e[31mred\e[0m \e]0;my title\a\a
deliver
time 10
evaluate
time 20
evaluate
focus 2 1
evaluate
key a - 1
key Enter - 1
key ArrowUp c 1
key c cs 1
key v cs 1
key PageUp s 1
evaluate
text 2 ls -la\r
paste sh1 1 hi\nthere
layout 2 10 20 200 100
settle
time 60
time 120
output sh1 \e[?1049h\e[?1007hX
deliver
time 140
evaluate
wheel 50 50 0 40
wheel 50 50 0 -80
pointer down 30 40 0 1
pointer move 80 40 0 1
pointer up 80 40 0 1
key c cs 1
pointer down 30 40 0 2
pointer up 30 40 0 2
pointer down 30 40 1 1
evaluate
output sh1 \e[?1049l\e[18t\e]10;?\a\e]11;?\a\e]12;?\a\e]4;1;?\a
deliver
exit sh1 3
deliver
time 400
evaluate
prop 2 2044 s none
settle
remove 2
settle
grid 2
