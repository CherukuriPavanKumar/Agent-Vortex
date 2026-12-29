// Brand mark: flat geometric vortex aperture, no glow or gradient.
export function VortexMark({ size = 18 }: { size?: number }) {
  return (
    <svg
      width={size}
      height={size}
      viewBox="0 0 24 24"
      fill="none"
      stroke="currentColor"
      strokeWidth="1.5"
      strokeLinecap="round"
      strokeLinejoin="round"
      aria-hidden="true"
    >
      <circle cx="12" cy="12" r="9" />
      <path d="M12 3a9 9 0 0 1 6.36 15.36" />
      <path d="M21 12a9 9 0 0 1-15.36 6.36" />
      <circle cx="12" cy="12" r="3" />
    </svg>
  );
}
