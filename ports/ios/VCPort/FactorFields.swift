import SwiftUI

extension ContentView {
    /// One secure password and one PIM field. Open, Create, Tools, and the
    /// nested password all use this. The value stays in the caller's state.
    @ViewBuilder
    func passwordAndPim(
        password: Binding<String>,
        passwordPrompt: String,
        passwordTag: String,
        pim: Binding<String>,
        pimPrompt: String,
        pimTag: String
    ) -> some View {
        passwordAndPim(
            password: password,
            passwordPrompt: passwordPrompt,
            passwordTag: passwordTag,
            pim: pim,
            pimPrompt: pimPrompt,
            pimTag: pimTag,
            between: { EmptyView() }
        )
    }

    @ViewBuilder
    func passwordAndPim<Between: View>(
        password: Binding<String>,
        passwordPrompt: String,
        passwordTag: String,
        pim: Binding<String>,
        pimPrompt: String,
        pimTag: String,
        @ViewBuilder between: () -> Between
    ) -> some View {
        SecureField(passwordPrompt, text: password)
            .neverSaveHistory()
            .portTag(passwordTag)
        between()
        TextField(pimPrompt, text: pim)
            .keyboardType(.numberPad)
            .portTag(pimTag)
        pimRangeNote(pim.wrappedValue)
    }

    /// A PIM out of range is refused by the native layer (#59); say why here.
    @ViewBuilder
    func pimRangeNote(_ text: String) -> some View {
        if !Pim.isValid(text) {
            Text(Pim.rangeMessage)
                .font(.caption)
                .foregroundColor(.red)
                .portTag("pim_range_error")
        }
    }
}
