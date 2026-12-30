size = 12
cols = [0.0] * size
diag = [0.0] * (2 * size)
anti = [0.0] * (2 * size)


def solve(row):
    if row == size:
        return 1
    total = 0
    c = 0
    while c < size:
        d = row + c
        a = row - c + size
        if cols[c] == 0.0:
            if diag[d] == 0.0:
                if anti[a] == 0.0:
                    cols[c] = 1.0
                    diag[d] = 1.0
                    anti[a] = 1.0
                    total = total + solve(row + 1)
                    cols[c] = 0.0
                    diag[d] = 0.0
                    anti[a] = 0.0
        c = c + 1
    return total


print(solve(0))
