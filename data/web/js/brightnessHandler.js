function minutesToTime(minutes) {
  const pad = (n) => String(n).padStart(2, "0");
  return `${pad(Math.floor(minutes / 60))}:${pad(minutes % 60)}`;
}

function timeToMinutes(time) {
  const [hours, minutes] = time.split(":").map(Number);
  return hours * 60 + minutes;
}

function brightnessHandler() {
  return {
    loading: false,
    loaded: false,
    day: 100,
    night: 20,
    schedule: false,
    start: "22:00",
    end: "07:00",
    statusMsg: "",

    utcOffset() {
      return -new Date().getTimezoneOffset();
    },

    zoneText() {
      const offset = this.utcOffset();
      return `UTC${offset < 0 ? "-" : "+"}${minutesToTime(Math.abs(offset))}`;
    },

    fetchBrightness() {
      this.loading = true;
      apiFetch("/api/v1/display/brightness")
        .then((r) => r.json())
        .then((data) => {
          if (data.status !== "ok") {
            this.statusMsg = data.message || "Failed to load brightness";
            return;
          }
          this.day = data.brightness;
          this.night = data.night_brightness;
          this.schedule = data.night_schedule;
          this.start = minutesToTime(data.night_start);
          this.end = minutesToTime(data.night_end);
          this.loaded = true;
          this.statusMsg = "";
        })
        .catch((err) => {
          this.statusMsg = "Failed to load brightness";
          console.error(err);
        })
        .finally(() => {
          this.loading = false;
        });
    },

    save() {
      if (!this.start || !this.end) {
        this.statusMsg = "Choose both times";
        return;
      }
      if (this.schedule && this.start === this.end) {
        this.statusMsg = "Start and end must be different";
        return;
      }

      this.loading = true;
      apiFetch("/api/v1/display/brightness", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          brightness: Number(this.day),
          night_brightness: Number(this.night),
          night_schedule: this.schedule,
          night_start: timeToMinutes(this.start),
          night_end: timeToMinutes(this.end),
          utc_offset: this.utcOffset(),
        }),
      })
        .then((r) => r.json())
        .then((data) => {
          this.statusMsg =
            data.status === "ok"
              ? "Brightness saved"
              : data.message || "Failed to save brightness";
        })
        .catch((err) => {
          this.statusMsg = "Failed to save brightness";
          console.error(err);
        })
        .finally(() => {
          this.loading = false;
        });
    },

    init() {
      this.fetchBrightness();
    },
  };
}
