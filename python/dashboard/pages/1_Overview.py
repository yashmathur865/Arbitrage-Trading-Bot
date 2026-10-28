"""
1_Overview.py — redirects to streamlit_app.py (the home page).

In Streamlit multi-page apps, the home page is streamlit_app.py.
This page exists in pages/ as a fallback navigation entry.
"""
import sys
import pathlib

_ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(_ROOT))

# Import and re-run the home page content.
exec(open(_ROOT / "python" / "dashboard" / "streamlit_app.py").read())
