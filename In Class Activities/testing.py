"""
ME130 Fall 2026 -- HW8 Problem 1(B) template
Solves the quadratic program
min_z z^T P z + q^T z
s.t. C z = d
with z = [x3; x2; x1; x0; u2; u1; u0] (11 entries: four 2D states, three scalar
inputs).
Fill in every block marked TODO, then run: python hw8_p1b_template.py
Requires: pip install numpy cvxpy
or python3 -m pip install numpy cvxpy
"""
import numpy as np
import cvxpy as cp
print("setting up")
# ---------------- System ----------------
dt = 1.0
A = np.array([[1.0, dt],
[0.0, 1.0]])
B = np.array([[0.5 * dt**2],
[dt]])
x_goal = np.array([1.0, 0.0])
n_z = 11 # length of z
# Handy building blocks for np.block([...]) -- use whichever you need.
I2 = np.eye(2)
Z22 = np.zeros((2, 2)) # 2x2 zero block (state columns)
Z21 = np.zeros((2, 1)) # 2x1 zero block (input columns)
# ---------------- TODO: cost ----------------
# P must be 11x11 and symmetric, q must have length 11.
P = np.block([
[np.zeros((8,8)), np.zeros((8,3))],
[np.zeros((3,8)), np.eye(3)]
])
q = np.zeros(11) # TODO
# ---------------- TODO: equality constraints ----------------
# Each row-block of C z = d encodes one constraint:
# the three dynamics steps, the goal condition, and the initial condition.
# Column order of C must match z = [x3, x2, x1, x0, u2, u1, u0].
C = np.block([
[-I2, A, Z22, Z22, B, Z21, Z21],
[Z22, -I2, A, Z22, Z21, B, Z21],
[Z22, Z22, -I2, A, Z21, Z21, B],
[ I2, Z22, Z22, Z22, Z21, Z21, Z21],
[Z22, Z22, Z22, I2, Z21, Z21, Z21]
])
d = np.concatenate([np.zeros(6), x_goal, np.zeros(2)])
print("initialized")
# ---------------- Solve (no changes needed below) ----------------
for name, M in [("P", P), ("q", q), ("C", C), ("d", d)]:
    if M is None:
        raise ValueError(f"Fill in {name} before running.")
print("Created")
z = cp.Variable(n_z)
objective = cp.Minimize(cp.quad_form(z, cp.psd_wrap(P)) + q @ z)
constraints = [C @ z == d]
prob = cp.Problem(objective, constraints)
print("solving")
prob.solve()
print("status:", prob.status)
print("optimal cost:", round(prob.value, 6))
zs = z.value
x3, x2, x1, x0 = zs[0:2], zs[2:4], zs[4:6], zs[6:8]
u2, u1, u0 = zs[8], zs[9], zs[10]
np.set_printoptions(precision=4, suppress=True)
for k, xk in enumerate([x0, x1, x2, x3]):
    print(f"x{k}* = {xk}")
for k, uk in enumerate([u0, u1, u2]):
    print(f"u{k}* = {uk:.4f}")