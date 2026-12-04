"""
Flag color predictor -- tiny single-head transformer, d_model = 8.

All matrices live in flag_model.json (next to this file):
    emb  12 x 8   token embeddings        pos  6 x 8   position embeddings
    Wq, Wk, Wv  8 x 8                     Wo   8 x 8   bo  8

Sequence format:  [REGION, color1, color2, ...]   (max 6 tokens incl. region)
The model predicts the next color (or END) from the last position.

Forward pass (per position i):
    x_i   = emb[tok_i] + pos[i]
    q, k, v = Wq x, Wk x, Wv x          (column-vector convention, like Wo)
    attn  = softmax(q k^T / sqrt(d) + causal mask) @ v
    h     = x + attn                      (residual; --no-residual to disable)
    logits = Wo h + bo                    -> 8 outputs (7 colors + END)

Run:
    python flag_predictor.py                 # interactive
    python flag_predictor.py AMERICAS red    # one-shot
    python flag_predictor.py --model other.json   # other 8-dim weights
"""
import argparse
import json
import os
import sys

import numpy as np

D_MODEL = 8   # every embedding / position / q / k / v / hidden vector has 8 elements
DEFAULT_MODEL_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "flag_model.json")


def load_model(path=DEFAULT_MODEL_PATH):
    """Load all matrices from JSON and check the shapes are 8-element based."""
    with open(path) as f:
        m = json.load(f)
    V, L = len(m["vocab"]), len(m["pos"])
    n_out = len(m["bo"])
    expected = {
        "emb": (V, D_MODEL), "pos": (L, D_MODEL),
        "Wq": (D_MODEL, D_MODEL), "Wk": (D_MODEL, D_MODEL), "Wv": (D_MODEL, D_MODEL),
        "Wo": (n_out, D_MODEL), "bo": (n_out,),
    }
    for name, shape in expected.items():
        got = np.array(m[name], dtype=float).shape
        if got != shape:
            raise ValueError(f"{path}: '{name}' has shape {got}, expected {shape}")
    return m


REGIONS = ["EUROPE", "AFRICA", "ASIA", "AMERICAS"]


class FlagModel:
    def __init__(self, m, residual=True):
        self.vocab = m["vocab"]
        self.idx = {w: i for i, w in enumerate(self.vocab)}
        self.emb = np.array(m["emb"], dtype=float)
        self.pos = np.array(m["pos"], dtype=float)
        self.Wq = np.array(m["Wq"], dtype=float)
        self.Wk = np.array(m["Wk"], dtype=float)
        self.Wv = np.array(m["Wv"], dtype=float)
        self.Wo = np.array(m["Wo"], dtype=float)
        self.bo = np.array(m["bo"], dtype=float)
        self.n_out = self.Wo.shape[0]          # 7 colors + END
        self.max_len = self.pos.shape[0]       # context length
        self.residual = residual

    def forward(self, tokens):
        ids = [self.idx[t] for t in tokens]
        n = len(ids)
        x = self.emb[ids] + self.pos[:n]
        q, k, v = x @ self.Wq.T, x @ self.Wk.T, x @ self.Wv.T   # i.e. W @ x_i
        scores = q @ k.T / np.sqrt(x.shape[1])
        scores = scores + np.triu(np.full((n, n), -np.inf), 1)   # causal mask
        w = np.exp(scores - scores.max(axis=1, keepdims=True))
        w /= w.sum(axis=1, keepdims=True)
        h = w @ v
        if self.residual:
            h = h + x
        logits = h @ self.Wo.T + self.bo
        return logits[-1], w

    def next_probs(self, tokens):
        logits, _ = self.forward(tokens)
        p = np.exp(logits - logits.max())
        return p / p.sum()

    def generate(self, tokens):
        tokens = list(tokens)
        while len(tokens) < self.max_len:
            nxt = self.vocab[int(np.argmax(self.next_probs(tokens)))]
            if nxt == "END":
                break
            tokens.append(nxt)
        return tokens


def show(model, tokens):
    if len(tokens) >= model.max_len:
        print(f"  Sequence is already at max length ({model.max_len}).")
        return
    p = model.next_probs(tokens)
    order = np.argsort(p)[::-1]
    print(f"\n  Input: {' -> '.join(tokens)}")
    print("  Next-token probabilities:")
    for i in order:
        bar = "#" * int(round(p[i] * 40))
        print(f"    {model.vocab[i]:>7s} {p[i]:6.1%} {bar}")
    print(f"  Prediction: {model.vocab[order[0]]}")
    full = model.generate(tokens)
    print(f"  Greedy full flag: {' -> '.join(full[1:]) or '(none)'}")


def parse(model, words):
    words = [w.strip() for w in words if w.strip()]
    if not words:
        raise ValueError("enter a region first")
    region = words[0].upper()
    if region not in REGIONS:
        raise ValueError(f"first word must be a region: {', '.join(REGIONS)}")
    colors = [w.lower() for w in words[1:]]
    valid = model.vocab[:model.n_out - 1]
    for c in colors:
        if c not in valid:
            raise ValueError(f"unknown color '{c}'. Valid: {', '.join(valid)}")
    return [region] + colors


def main():
    ap = argparse.ArgumentParser(description="Predict next flag colors.")
    ap.add_argument("words", nargs="*", help="REGION color color ...")
    ap.add_argument("--model", default=DEFAULT_MODEL_PATH, help="path to model JSON (default: flag_model.json)")
    ap.add_argument("--no-residual", action="store_true", help="logits from attention output only")
    args = ap.parse_args()

    try:
        m = load_model(args.model)
    except (OSError, ValueError, KeyError) as e:
        sys.exit(f"Error loading model: {e}")
    model = FlagModel(m, residual=not args.no_residual)
    print(f"Loaded model: {m.get('params')} params, acc={m.get('acc')}, loss={m.get('loss')}")

    if args.words:
        try:
            show(model, parse(model, args.words))
        except ValueError as e:
            sys.exit(f"Error: {e}")
        return

    print(f"Regions: {', '.join(REGIONS)}")
    print(f"Colors:  {', '.join(model.vocab[:model.n_out - 1])}")
    print("Type a region then any colors so far, e.g.  'europe red white'  (q to quit)")
    while True:
        try:
            line = input("\n> ")
        except (EOFError, KeyboardInterrupt):
            print()
            break
        if line.strip().lower() in ("q", "quit", "exit"):
            break
        try:
            show(model, parse(model, line.replace(",", " ").split()))
        except ValueError as e:
            print(f"  Error: {e}")


if __name__ == "__main__":
    main()
