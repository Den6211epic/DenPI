# DenPI

# 

DenPI is a Geometry Dash mod that exposes real-time game events to Python — letting you react to in-game moments with code. Make your LED strip pulse when you die, match your room lighting to the level's background color, and much more.

#

## Getting Started

### Step 1 — Install the Mod

Click **Install** inside Geometry Dash. After installation, a new button will appear:
- At the **bottom of the main menu**
- Inside the **pause menu**

Click it to reveal your **API key**. Keep it safe!

---

### Step 2 — Install the Python Package

Open your terminal and run:

```bash
pip install DenPI
```

---

### Step 3 — Set Up Your Project

Add the following to the **top of your Python file**:

```python
import DenPI

KEY = "your-DenPI-key-here"
```

---

### Step 4 — Listen for Events

Use `DenPI.call()` with one or more **keywords** to listen for game events:

```python
result = DenPI.call(KEY, "keyword1")
```

> See the full list of available keywords on the **GitHub page** (find it in the Geode side panel).

---

## Quick Example

```python
import DenPI
from time import sleep
from your_ledstrip_provider import set_led_color

KEY = "your-DenPI-key-here"

while True:
    # Sync LED color to the current level background
    bg = DenPI.call(KEY, "color-id[1000]")
    set_led_color(bg)

    # Flash red on death, then turn off
    if DenPI.call(KEY, "death") == True:
        set_led_color((255, 0, 0))
        while DenPI.call(KEY, "death") == True:
            pass
```

> Found a bug? Come report it in my **Discord server**.
# 
> Support for Java, C++ and C#, Minecraft, Among Us, Portal and Portal 2 are coming soon! (maybe)
