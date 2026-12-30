n = 1000000
text = ""
hits = 0

i = 0
while i < n:
    word = "item" + str(i)
    if "7" in word:
        hits = hits + 1
        text = text + "x"
    i = i + 1
print(hits)
print(len(text))
